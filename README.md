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
| Sleep and wake | works; an incoming call wakes the tablet |
| Speakers, built-in microphone | works |
| Front and rear camera, rear autofocus | works with the patched libcamera, see below; the colours are not calibrated |
| Charging | works |
| USB devices on an OTG adapter | works, tried with a mouse |
| Battery charge limit | can be switched on, see below; not tested through a full charge yet |
| 4G data, SMS, phone calls with sound, ringtone | works with GNOME, see below |
| SIM PIN | included, not tested |
| GPS | included, not tested on Linux yet |
| Headphones, headset microphone, headset calls | set up, not tested |
| Hardware video decoding | the driver loads the open firmware; Firefox cannot use it yet |

There is no charging screen: the tablet starts Linux whenever it is powered on.

## Install

You need TWRP on the tablet and `adb` and `zstd` on the PC. `nix develop` provides `adb`, `zstd` and
`heimdall`.

### TWRP, from Linux with Heimdall

Skip this if the tablet already has TWRP. Installing it trips Samsung's Knox warranty bit for good.
Charge the tablet first.

1. In Android, open Settings → About tablet → Software information and tap Build number seven times. Then
   switch on **OEM unlock** in Settings → Developer options. Without it the tablet refuses to start with
   "Custom binary blocked by FRP lock".
2. Download `twrp-3.5.1_9-0-gtaxllte.img` from [TWRP's page for the `gtaxllte`](https://dl.twrp.me/gtaxllte/)
   and check it:

   ```sh
   echo "5628a9270427811825cc3c67052a061e521d0e1bf176ea056dfce0c662b8dc0c  twrp-3.5.1_9-0-gtaxllte.img" | sha256sum -c
   ```

3. Switch the tablet off. Hold **Home + Power + Volume Down** until a warning appears, press **Volume Up**
   to accept it, and connect the USB cable.
4. Write TWRP to the recovery partition:

   ```sh
   heimdall detect
   heimdall flash --RECOVERY twrp-3.5.1_9-0-gtaxllte.img --no-reboot
   ```

   If Heimdall may not open the device, run it as root: `sudo "$(command -v heimdall)" ...`.
5. `--no-reboot` matters: if Android starts now, it puts Samsung's recovery back. Unplug the cable and
   hold **Home + Power + Volume Down** until the screen goes black. Straight away, switch to
   **Home + Power + Volume Up** and hold until TWRP appears. If Android starts instead, repeat from step 3.

Home + Power + Volume Up with the tablet switched off starts TWRP from then on.

### Debian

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

The root filesystem grows to the full size on the first boot. Log in as `debian` with the password
`debian`.

## First login

**User: `debian`, password: `debian`**, the same in every image: for the login and lock screen, `sudo` and
SSH. Change it right away, in the desktop's settings or with `passwd`.

To log in from a PC, leave the USB cable connected. The PC gets an address from the tablet:

```sh
ssh debian@172.16.42.1
```

SSH accepts passwords only over the USB cable; over Wi-Fi it needs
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

### Cameras and sound

The desktop images carry these packages from Debian's backports:

- libcamera 0.8.0, rebuilt with `libcamera/patches`: support for this tablet's camera interface, and
  an autofocus series that libcamera is still reviewing.
- PipeWire 1.6.9, rebuilt for that libcamera with `libcamera/pipewire-patches`.
- WirePlumber, unchanged.

`/etc/libcamera/configuration.yaml` makes libcamera process the picture on four processor cores
instead of the graphics chip, which has only one core and is busy with the desktop.

`/etc/apt/preferences.d/libcamera-t585` keeps apt from replacing the first two. Once Debian supports
the cameras, delete that file and run `sudo apt update && sudo apt full-upgrade`. WirePlumber is
updated from backports as usual.

### Phone, messages and mobile data

Put in a SIM and start the tablet. NetworkManager handles mobile data and asks for the SIM's PIN.
GNOME has Calls and Chats for calls and SMS, KDE has Dialer and Spacebar. On the console:

```sh
mmcli -m any                      # state, signal, operator
sudo nmcli connection add type gsm ifname '*' con-name mobile apn YOUR-APN
```

- A 4G network lets a SIM in only with the right APN. The tablet looks it up in Debian's list of carriers
  and remembers the one that last connected. If the SIM does not get onto the network, set up a mobile
  data connection with your carrier's APN.
- Calls are heard on the output chosen in the desktop's sound menu, speaker or headphones, also when
  it is changed during a call. The speaker button in the call window does nothing. Bluetooth headsets
  do not work for these calls.
- Calls use the carrier's 2G or 3G network. Where only 4G is left, they do not work: VoLTE is not
  supported.
- An SMS is saved on the tablet before the network is told that it arrived. MMS is not set up.

How it works: `shannond` drives the modem. `t585-mm` shows it to the desktop the way ModemManager
does, and runs in place of ModemManager, so USB modems are not supported. On the first start
`t585-modem-prepare` copies the modem's firmware from the tablet's `RADIO` partition and its data from
`EFS`. It only reads `EFS`. The copy in `/var/lib/t585-modem` holds the tablet's IMEI: never
publish it, or an image of a tablet that has been started.

The sound of a call does not pass through Linux: the mixer chip connects the modem to the codec.
`t585-call-sound` switches that on during a call and passes on the desktop's output, volume and mute.

### GPS

Programs that ask geoclue for the location get it from the tablet's own receiver, which runs only
while one asks. It works without a SIM. The first position takes longest, near a window or outside: the
receiver has to collect the satellites' orbits first, and saves them for the next time. Nothing is
downloaded for it.

### Buttons

In GNOME, Home opens the app grid and the recent apps key shows the open windows. The back key sends
the normal Back key, which only some programs use.

### USB

The tablet does not sleep while it is connected to a PC, so the connection stays up. To let it sleep, as
root, until the next reboot:

```sh
echo disabled > /sys/bus/i2c/devices/3-0025/power/wakeup
```

With an OTG adapter it powers USB devices from its own battery.

### Battery charge limit

For a tablet that stays plugged in: charging stops at 80% and starts again below 75%. In GNOME, switch
on battery health preservation in Settings → Power. Without a desktop, set it by hand as root; it is
lost at a reboot:

```sh
cd /sys/class/power_supply/sm5703-fuelgauge
echo 80 > charge_control_end_threshold
echo 75 > charge_control_start_threshold
```

The kernel enforces the limit, so it does not work while the tablet sleeps.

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
`scripts/build-libcamera.sh out/libcamera` and `LIBCAMERA=out/libcamera` do the same for libcamera and
PipeWire, and `scripts/build-modem.sh out/modem` and `MODEM=out/modem` for the modem and GPS programs,
which every variant uses.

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
| `libcamera/` | camera library and PipeWire patches and build |
| `modem/` | modem and GPS programs: pinned sources, patches, our own programs (`src/`) and services (`files/`) |
| `scripts/` | the build steps |

## Credits

- [Alessandro Fontana](https://github.com/alessandro-fontana/linux-exynos7870): the SM-T580 kernel
  work in `patches/01-gtaxlwifi-fontana`, the
  [loader](https://github.com/alessandro-fontana/android_external_gtaxl-loader) and the boot image tool.
- [Davide Palma (ElDavo)](https://github.com/ElDavoo/linux-exynos7870): the SM-T585, modem and GNSS
  work in `patches/02-gtaxllte-eldavoo`.
- Martin Štrobl: the [kernel's modem driver](https://github.com/ElDavoo/linux-exynos7870/commit/1dff64c9a870aea2eb36c40311399123b9d8fa60),
  with its mailbox, clock and device tree.
- Shigeaki Asai: two video codec fixes, for playing on
  [after a seek](https://github.com/torvalds/linux/commit/04bb10329fe3a581f26d84d33ed4a3c0e2c26584) and
  [after the end of a stream](https://github.com/torvalds/linux/commit/360180e85929a1b1c4ea281243d8cad243b4d5de).
- Markuss Broks: the 2022 driver that the SM5703
  [power chip's driver](https://github.com/alessandro-fontana/linux-exynos7870/commit/f2499d78cd478c0cc037568d2293373853426bd7)
  is based on.
- Matt Sullivan: the charger's
  [input current regulation](https://github.com/alessandro-fontana/linux-exynos7870/commit/a5c6093d9402dd88f96b2bd559be97a9e3fb7ce1).
- Isaac J. Manjarres: Android's shared memory calls [on memfd](https://github.com/alessandro-fontana/linux-exynos7870/commit/59efe43a4fe67727513472e57c1af4f591b6ddd2)
  and [on shmem files](https://github.com/alessandro-fontana/linux-exynos7870/commit/9a3e1902e03f5446023563e42d0d8f686144ed11).
- Lee Jones, Neill Kapron and Elson Roy Serrao: [USB state events](https://github.com/alessandro-fontana/linux-exynos7870/commit/c3bb82fd1fe2c2a113dbd971d701bdba59e38a70) for Android.
- [TWRP](https://twrp.me/samsung/samsunggalaxytaba101lte2016.html) for this tablet, maintained by srgrusso,
  and [Heimdall](https://git.sr.ht/~grimler/Heimdall) are used to install; neither is included here.
- Mesa patches: Alessandro Fontana, Davide Palma (ElDavo) and shai8tei, from
  [gtaxlwifi-lineageos](https://github.com/alessandro-fontana/gtaxlwifi-lineageos).
- libcamera autofocus patches: Milan Zamazal, from the
  [libcamera mailing list](https://patchwork.libcamera.org/series/6435/mbox/).
- PipeWire patch for libcamera 0.8: Barnabás Pőcze, from
  [PipeWire](https://gitlab.freedesktop.org/pipewire/pipewire/-/commit/15c4a92ceae560a4e8c6c14b8c338db075860a57).
- [open-exynos-mfc](https://github.com/ElDavoo/open-exynos-mfc), the video codec firmware, by Davide Palma.
- The [modem route](https://github.com/a3y17lte-mainline/kernel_samsung_exynos7870/commit/f07ad12b0bb6569ca50bfe9e460caf4991796eb3)
  of the Galaxy A3's mixer driver by Martin Štrobl: our kernel patch for the sound of calls uses its
  registers and values.
- [shannond](https://github.com/ElDavoo/hardware_samsung_shannond), the modem program, by Martin Štrobl
  and Davide Palma, with [libsamsung-ipc](https://github.com/ElDavoo/external_libsamsung-ipc) by
  the Replicant project's authors and Martin Štrobl.
- [open-exynos-gnss](https://github.com/ElDavoo/open-exynos-gnss) and its
  [firmware](https://github.com/ElDavoo/open-exynos-gnss-firmware), the GPS receiver, by Davide Palma. It
  uses [RTKLIB](https://github.com/rtklibexplorer/RTKLIB) by T. Takasu and others.
- [s21-modem](https://github.com/PhialsBasement/s21-modem) by PhialsBasement showed how to put such a modem
  on the desktop in place of ModemManager. `t585-mm` follows that idea; none of its code is used.

Each patch names its author and its original commit.

## License

GPL-2.0-only, see [LICENSE](LICENSE), except where a file says otherwise:

- `boot/gtaxl_bootimg.py` is from the LineageOS Project, under
  [Apache-2.0](LICENSES/Apache-2.0.txt).
- `mesa/patches` changes Mesa and is under its MIT license. The video firmware is MIT too.
- `libcamera/patches` changes libcamera and is under its LGPL-2.1-or-later license.
  `libcamera/pipewire-patches` changes PipeWire and is under its MIT license.
- `modem/`: shannond, `modem/patches`, `t585-mm`, `t585-call-sound` and the SMS code are GPL-2.0-or-later. The GPS receiver
  and firmware are MIT, RTKLIB is BSD-2-Clause. Every release has their exact sources in
  `t585-modem_*.sources.tar.xz`.
- Some files added by the kernel patches carry their own GPL-compatible license line.

The images also contain Debian packages under their own licenses, and Wi-Fi and Bluetooth firmware
from Debian's `non-free-firmware`, which is not open source.
