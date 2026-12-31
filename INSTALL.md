# Install

**Only for the SM-T585.** Installing erases the tablet, and ***you do it at your own risk***.

You need TWRP on the tablet and `adb` and `zstd` on the PC. `nix develop` provides `adb`, `zstd` and
`heimdall`.

## TWRP, from Linux with Heimdall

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

## Debian

There are two ways to install. The files are the same, only the place of the root filesystem differs:

| | Uses | Space on a 32 GB tablet |
|---|---|---|
| **A. Normal** | `USERDATA` | 25.3 GiB |
| **B. LVM** | `USERDATA` and Android's `SYSTEM`, joined into one volume | 28.6 GiB |

Take A if you are not sure. B gives 3.3 GiB more, but TWRP cannot open the system without the `lvm` program,
and damage to either partition loses all of it. Neither changes the partition table, so Android can be
installed again. Changing from one to the other means installing again.

### Prepare

1. Back up the tablet first, above all the `EFS` partition. It holds the IMEI and cannot be recreated.
2. Start TWRP and connect USB. Check that the partitions are the expected ones:

   ```sh
   adb shell 'ls -l /dev/block/platform/13540000.dwmmc0/by-name' | grep -E 'BOOT|SYSTEM|USERDATA'
   ```

   `BOOT` must be `mmcblk0p9`, `SYSTEM` must be `mmcblk0p19` and `USERDATA` must be `mmcblk0p23`. Stop if
   they are not.


The commands below use the GNOME image. For the others, change the name.

### A. Normal

**This erases everything in `USERDATA`:**

```sh
adb shell 'umount /sdcard; umount /data; grep mmcblk0p23 /proc/mounts'   # must print no mount
zstd -dc rootfs-gnome.img.zst | gzip -1 | adb exec-in 'gzip -dc | dd of=/dev/block/mmcblk0p23 bs=1048576; sync'
```

Go on with [Write the boot image](#write-the-boot-image).

### B. LVM

If the tablet already has an LVM install, wipe System and Data in TWRP first. Otherwise the partitions
cannot be joined again.

1. Copy the `lvm` program from the release to the tablet's memory and prepare TWRP for it:

   ```sh
   adb push lvm /tmp/lvm
   adb shell 'chmod 755 /tmp/lvm; mkdir -p /run/lock/lvm /run/lvm /etc/lvm /dev/mapper; ln -s /dev/device-mapper /dev/mapper/control'
   ```

2. Join the partitions. **This erases everything in `SYSTEM` and `USERDATA`:**

   ```sh
   adb shell 'umount /system; umount /sdcard; umount /data; grep -E "mmcblk0p(19|23) " /proc/mounts'   # must print no mount
   adb shell '/tmp/lvm pvcreate -y /dev/block/mmcblk0p19 /dev/block/mmcblk0p23'
   adb shell '/tmp/lvm vgcreate t585 /dev/block/mmcblk0p23 /dev/block/mmcblk0p19'
   adb shell '/tmp/lvm lvcreate -y -l 100%FREE -n root --config "activation { udev_sync=0 udev_rules=0 }" t585'
   ```

   The names must be `t585` and `root`: the boot image looks for them. Messages about a leaked file
   descriptor are harmless.
3. Write the image to the new volume:

   ```sh
   zstd -dc rootfs-gnome.img.zst | gzip -1 | adb exec-in 'gzip -dc | dd of=/dev/mapper/t585-root bs=1048576; sync'
   ```

To go back to A or to Android later, wipe System and Data in TWRP first.

### Write the boot image

```sh
adb push boot.img /tmp/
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
