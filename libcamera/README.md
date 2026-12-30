# Cameras

Two packages from Debian's backports, rebuilt:

- **libcamera 0.8.0** with `patches`:
  - 0001 to 0017: autofocus for cameras without an image processor, by Milan Zamazal, from the
    [libcamera mailing list](https://patchwork.libcamera.org/series/6435/mbox/). libcamera is still reviewing it.
  - 0018 and 0019, ours: this tablet's camera interface, and autofocus while the processor handles the
    picture.
- **PipeWire 1.6.9** with `pipewire-patches`, to work with that libcamera. The patch is by Barnabás Pőcze, from
  [PipeWire](https://gitlab.freedesktop.org/pipewire/pipewire/-/commit/15c4a92ceae560a4e8c6c14b8c338db075860a57).

Both cameras and the rear autofocus work. The colours are not calibrated.

`/etc/libcamera/configuration.yaml` in the images makes libcamera process the picture on four processor
cores instead of the graphics chip, which has only one core and is busy with the desktop.

`libcamera/build.sh out/libcamera` builds them and needs an arm64 machine.

In the images, `/etc/apt/preferences.d/libcamera-t585` keeps apt from replacing them. Once Debian supports the
cameras, delete that file and run `sudo apt update && sudo apt full-upgrade`.

`patches` is under libcamera's LGPL-2.1-or-later license, `pipewire-patches` under PipeWire's MIT license.
