# sm-t585-linux

Debian on a mainline Linux kernel for the Samsung Galaxy Tab A 10.1 (2016) LTE:
SM-T585, `gtaxllte`, Exynos 7870. No Android.

**Only for the SM-T585.** Installing erases the tablet, and ***you do it at your own risk***:
see [INSTALL.md](INSTALL.md).

## Images

| File | What it is |
|---|---|
| `boot.img` | loader, kernel 7.3.11 and initramfs; the same for every variant |
| `rootfs-console.img` | Debian 13 with SSH, no desktop |
| `rootfs-gnome.img` | the console image plus Debian's `task-gnome-desktop` |
| `rootfs-kde.img` | the console image plus Debian's `task-kde-desktop` |

User `debian`, password `debian`.

## Status

Tested on a tablet with the GNOME image.

### Works

| Part | Notes |
|---|---|
| Boot, internal storage, USB network, SSH | |
| Touchscreen, touch keys, Home and volume buttons | |
| Screen, GPU, GNOME | |
| Wi-Fi, Bluetooth | |
| Sleep and wake | an incoming call wakes the tablet |
| Speakers, wired headphones, built-in microphone | |
| Bluetooth headsets | in both normal mode and calling mode; tried with one headset |
| 4G data, SMS, ringtone | |
| Phone calls | on the speakers, wired headphones or a Bluetooth headset, which can be changed during a call |
| Front and rear camera | with autofocus on the rear one |
| Video chip | plays videos in Firefox and records the camera |
| Charging, USB devices on an OTG adapter | |

### Needs attention

| Part | Notes |
|---|---|
| Camera calibration | the colours of both cameras are not calibrated |
| GPS | reports wrong positions, do not rely on it |
| Rear camera recording | about 20 pictures per second in 1080p |
| Video players other than Firefox | jumping to another position can freeze them |
| KDE image | not tried on a tablet |
| SIM PIN, microphone of a wired headset | set up, not tested |
| Battery charge limit | not tested through a full charge |

### Does not work

| Part | Notes |
|---|---|
| VoLTE | calls need the carrier's 2G or 3G network |
| Calls on USB headsets | |
| Charging screen | the tablet starts Linux whenever it is powered on |

## The parts

Each folder has a README with what was changed, why, by whom, and how to use it.

| Folder | What it is about |
|---|---|
| [`kernel/`](kernel/README.md) | the kernel and its patches |
| [`boot/`](boot/README.md) | the boot image, the loader and the initramfs |
| [`rootfs/`](rootfs/README.md) | the Debian images: sound, Firefox, buttons, USB, battery |
| [`modem/`](modem/README.md) | calls, SMS, mobile data and GPS |
| [`mesa/`](mesa/README.md) | the graphics library |
| [`libcamera/`](libcamera/README.md) | the cameras |

## Build

With Nix and Docker:

```sh
nix develop
kernel/fetch.sh linux
kernel/build.sh linux out/kernel
boot/build.sh linux out/kernel out/boot.img
rootfs/build.sh console out/kernel out/rootfs-console.img
```

The packages for the desktops and the modem need an arm64 machine, see [`rootfs/`](rootfs/README.md#build).
GitHub builds all images on every push to `main` and on pull requests. A `v*` tag publishes them as a
release.

## Credits

This project stands on the work of many people. Thank you all.

- **Alessandro Fontana** brought mainline Linux to the SM-T580, the Wi-Fi model of this tablet. Most of our
  kernel patches are his, and so are the loader and the boot image tool that let the tablet start Linux, and
  one of the Mesa patches.
- **Davide Palma (ElDavo)** took it to the SM-T585. From him we have the LTE model's kernel patches, the open
  firmware for the video chip, the GPS receiver and its firmware, and a Mesa patch.
  He also found a bug in the video driver that we then fixed.
- **Martin Štrobl** wrote the kernel's modem driver and, with Davide Palma, the program that drives the modem. His
  work on the Galaxy A3 showed us how the sound of a phone call gets from the modem to the speakers.
- **The Replicant project** wrote libsamsung-ipc, which speaks the language of Samsung's modems.
- **PhialsBasement** had the idea of showing such a modem to the desktop as ModemManager does. That is why calls,
  SMS and mobile data work in normal apps.
- **T. Takasu** and the other authors of RTKLIB wrote the calculations behind the GPS receiver.
- **Milan Zamazal** wrote the autofocus for libcamera, and **Barnabás Pőcze** the change that lets PipeWire work with
  the new libcamera. They gave us a rear camera that focuses.
- **shai8tei** fixed the Mesa bug that broke icons and rounded corners in Firefox on graphics chips like this one.
- **Shigeaki Asai** fixed jumping in videos and playing on after their end in the video driver.
- **Markuss Broks** and **Matt Sullivan** did the groundwork for the power chip and for charging.
- **Isaac J. Manjarres**, **Lee Jones**, **Neill Kapron** and **Elson Roy Serrao** wrote kernel changes for Android
  that came with the SM-T580 patches.
- **Frédéric Danis** and Collabora wrote WirePlumber's example for the PinePhone, whose idea our Bluetooth headset
  calls follow.
- **Raspberry Pi** maintains the FFmpeg that lets Firefox play videos on the video chip.
- **srgrusso** maintains TWRP for this tablet, and **the Heimdall project** the tool that installs it. **LineageOS** wrote
  the boot image tool that ours comes from.

The README of each part says exactly what is whose, and each patch names its author and its original commit.

## License

GPL-2.0-only, see [LICENSE](LICENSE), except where a file or the README of its folder says otherwise.

The images also contain Debian packages under their own licenses, and Wi-Fi and Bluetooth firmware
from Debian's `non-free-firmware`, which is not open source.
