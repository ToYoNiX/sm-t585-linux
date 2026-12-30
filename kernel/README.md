# Kernel

Linux 7.3.11 from kernel.org, patched during the build. `kernel.conf` has the version and checksum,
`linux.config` what is switched on and off on top of the tablet's `gtaxlwifi_defconfig`: no Android, no
hardware that this tablet does not have.

```sh
kernel/fetch.sh linux              # download and patch
kernel/build.sh linux out/kernel   # kernel, modules and device tree
```

## Patches

They are applied in this order:

| Folder | What it brings |
|---|---|
| `01-gtaxlwifi-fontana` | the SM-T580, the Wi-Fi model: most of the hardware |
| `02-gtaxllte-eldavoo` | the SM-T585: modem and GPS, and fixes for Wi-Fi and the video chip |
| `03-gtaxllte-debian` | ours, for Debian on the SM-T585 |

What ours do:

| Patch | Why |
|---|---|
| 0001 accelerometer matrix | the screen was upside down |
| 0002 eMMC in HS200 | reads failed with CRC errors and had to be repeated |
| 0003 charge limits | charging can stop at a chosen level |
| 0004 modem in the mixer | sound of phone calls |
| 0005 camera lens | the autofocus motor hit its stop with a loud click |
| 0006 chip name | programs showed the processor as "gtaxlwifi" |
| 0007 16 spare decoder buffers | Firefox stopped for seconds while playing |
| 0008 first picture | HEVC and MPEG videos lost everything up to the second key picture. Davide Palma found the bug |
| 0009 encoder headers | recordings lost their first pictures |
| 0010 encoder buffer count | VP8 recording did not start |
| 0011 NV12 in one buffer | GStreamer crashed when recording |
| 0012 room for large pictures | 1080p videos of a high bitrate did not play |
| 0013 Bluetooth in the mixer, microphone mute | calls on Bluetooth headsets, muting a call |
| 0014 Bluetooth chip's sound settings | the chip and the mixer did not understand each other |

## Sound of calls

The sound of a call never passes through the CPU. The mixer chip (S1402x) connects the modem to the codec
or, for a headset, to the Bluetooth chip. Its controls:

| Control | What it does |
|---|---|
| `Modem Call Switch` | connects the modem |
| `Modem Playback Switch`, `Modem Playback Volume` | the other end's voice |
| `Modem Capture Switch` | whether the modem gets the microphone |
| `Bluetooth Switch` | Bluetooth in the place of the codec |
| `Bluetooth Jack` | always unplugged, so that desktops list a headset only once |

Debian's settings for the Bluetooth chip send 256 clocks per frame with a short sync, the mixer expects I2S
with 32. Patch 0014 puts Samsung's values in place while the settings are loaded; the file itself stays
Debian's. They use 8 kHz sound: wideband calls (mSBC) are not tried yet.

## Credits

- [Alessandro Fontana](https://github.com/alessandro-fontana/linux-exynos7870): the SM-T580 kernel
  work in `01-gtaxlwifi-fontana`.
- [Davide Palma (ElDavo)](https://github.com/ElDavoo/linux-exynos7870): the SM-T585, modem and GNSS
  work in `02-gtaxllte-eldavoo`.
- Martin Štrobl: the [modem driver](https://github.com/ElDavoo/linux-exynos7870/commit/1dff64c9a870aea2eb36c40311399123b9d8fa60),
  with its mailbox, clock and device tree, and the
  [modem route](https://github.com/a3y17lte-mainline/kernel_samsung_exynos7870/commit/f07ad12b0bb6569ca50bfe9e460caf4991796eb3)
  of the Galaxy A3's mixer driver, whose registers and values patch 0004 uses.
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

Some files added by the patches carry their own GPL-compatible license line.
