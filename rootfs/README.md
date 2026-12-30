# Debian images

Debian 13 with the packages in `variants/` and `desktop-packages`, the settings in `overlay*/`, and the files
in `files.conf`, which are downloaded and checked during the build.

## Sound

WirePlumber and PipeWire handle the sound, also of phone calls. The sound card has two sets of profiles, in
`/usr/share/alsa/ucm2/conf.d/gtaxlwifi`: "HiFi", and "Voice Call" for as long as a call lasts.

A Bluetooth headset has two entries in the sound menu:

- **Headphones** is the normal mode, with the best sound.
- **Handsfree** is the calling mode: it has the headset's microphone, with the sound quality of a phone call. Calls and programs that
  record switch to it by themselves, and back afterwards.

In call mode the headset's sound goes over wires between the mixer and the Bluetooth chip.
`/usr/share/wireplumber/scripts/t585-headset.lua` keeps the two ends together, and keeps the sound on the output
that was picked while the profile changes. The idea comes from WirePlumber's example for the PinePhone,
by Frédéric Danis of Collabora. It was tried with one headset. A paired headset connects by itself after the login.

| File in `/etc/wireplumber/wireplumber.conf.d` | What it does |
|---|---|
| `50-tablet-sound.conf` | 16 bit samples, the hardware refuses 24 |
| `51-calls.conf` | keeps the codec's clock running during a call |
| `52-bluetooth-calls.conf` | headset calls over the wires, and the script |

## Firefox and videos

- Firefox asks sites for their Android tablet pages, which are much lighter, and installs the add-on Video
  Background Play Fix, which lets videos play on in the background.
- FFmpeg comes from Raspberry Pi's Debian archive: it hands pictures from the video chip to Firefox without
  copying them. apt takes nothing else from there.
- The video chip's firmware is [open-exynos-mfc](https://github.com/ElDavoo/open-exynos-mfc) by Davide Palma, under
  the MIT license.
- The camera app records on the video chip at 12 Mbit/s. The rear camera gets about 20 pictures per second in
  1080p: GStreamer converts the colours on one processor core, which is the limit.
- Players that use GStreamer, such as Showtime, can freeze when you jump to another position in a video: its
  plugin for the video chip then waits for itself. If the player does not open again, restart the tablet.
  Firefox does not use GStreamer for videos and is not affected.

## Buttons

In GNOME, Home opens the app grid and the recent apps key shows the open windows. The back key sends
the normal Back key, which only some programs use.

## USB

The tablet does not sleep while it is connected to a PC, so the connection stays up. To let it sleep, as
root, until the next reboot:

```sh
echo disabled > /sys/bus/i2c/devices/3-0025/power/wakeup
```

With an OTG adapter it powers USB devices from its own battery.

## Battery charge limit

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

```sh
rootfs/build.sh console out/kernel out/rootfs-console.img
```

The other variants are `gnome` and `kde`. These packages are built separately, on an arm64 machine, and
passed on:

| Build | Pass as | Without it |
|---|---|---|
| `mesa/build.sh out/mesa` | `MESA=out/mesa` | Debian's Mesa |
| `libcamera/build.sh out/libcamera` | `LIBCAMERA=out/libcamera` | Debian's libcamera and PipeWire |
| `modem/build.sh out/modem` | `MODEM=out/modem` | no modem, no GPS |

`FRESH=1` reinstalls Debian instead of using the cached installation. `REGISTRY` sets a Docker registry cache,
with a trailing slash. `BOARD_BIN` adds your own [Wi-Fi calibration](../INSTALL.md#wi-fi-calibration).
