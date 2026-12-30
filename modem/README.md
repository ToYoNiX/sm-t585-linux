# Calls, messages, mobile data and GPS

## Using it

Put in a SIM and start the tablet. NetworkManager handles mobile data and asks for the SIM's PIN.
GNOME has Calls and Chats for calls and SMS, KDE has Dialer and Spacebar. On the console:

```sh
mmcli -m any                      # state, signal, operator
sudo nmcli connection add type gsm ifname '*' con-name mobile apn YOUR-APN
```

- A 4G network lets a SIM in only with the right APN. The tablet looks it up in Debian's list of carriers
  and remembers the one that last connected. If the SIM does not get onto the network, set up a mobile
  data connection with your carrier's APN.
- Calls use the carrier's 2G or 3G network. Where only 4G is left, they do not work: VoLTE is not
  supported.
- An SMS is saved on the tablet before the network is told that it arrived. MMS is not set up.

### During a call

- A call starts on wired headphones if they are plugged in, else on a connected Bluetooth headset, else on the
  speakers. The sound menu changes the output at any time; for a Bluetooth headset, both of its entries mean
  the headset. Afterwards the output is the one from before the call.
- **Mute** in the Calls app silences the microphone in use, also when the output changes. It is always off
  again after the call. On a very busy tablet it can fail: the app shows mute while the other end still
  hears you.
- **Speaker** in the Calls app switches between the speakers and the headphones or headset. With nothing
  connected, a message says so.
- Calls do not work on USB headsets.

### GPS

**It reports wrong positions and needs work: do not rely on it.** The cause is not known yet.

Programs that ask geoclue for the location get it from the tablet's own receiver, which runs only
while one asks. It works without a SIM. The first position takes longest, near a window or outside: the
receiver has to collect the satellites' orbits first, and saves them for the next time. Nothing is
downloaded for it.

## How it works

| Program | What it does |
|---|---|
| `shannond` | drives the modem |
| `t585-mm` | shows it to the desktop the way ModemManager does, and runs in its place: USB modems are not supported |
| `t585-modem-prepare` | on the first start, copies the modem's firmware from the `RADIO` partition and its data from `EFS`, which it only reads |
| `t585-callaudio` | the mute and speaker buttons of the Calls app, in place of `callaudiod`, which does not accept this sound card |
| `t585-gps` | the GPS receiver |

The copy in `/var/lib/t585-modem` holds the tablet's IMEI: **never publish it, or an image of a tablet that has
been started.**

The sound of a call does not pass through Linux, the [mixer chip](../kernel/README.md#sound-of-calls) connects
it. WirePlumber notices the call through `t585-mm` and picks the sound card's "Voice Call" profile, as on the
PinePhone; the [images](../rootfs/README.md#sound) have the profiles.

## Build

`modem/build.sh out/modem` builds the packages `t585-modem` and `t585-callaudio` and needs an arm64 machine.
`modem.conf` pins the sources, `patches` changes shannond, `src/` has our own programs and `files/` the services.

## Credits and licenses

- [shannond](https://github.com/ElDavoo/hardware_samsung_shannond), the modem program, by Martin Štrobl
  and Davide Palma, with [libsamsung-ipc](https://github.com/ElDavoo/external_libsamsung-ipc) by
  the Replicant project's authors and Martin Štrobl.
- [open-exynos-gnss](https://github.com/ElDavoo/open-exynos-gnss) and its
  [firmware](https://github.com/ElDavoo/open-exynos-gnss-firmware), the GPS receiver, by Davide Palma. It
  uses [RTKLIB](https://github.com/rtklibexplorer/RTKLIB) by T. Takasu and others.
- [s21-modem](https://github.com/PhialsBasement/s21-modem) by PhialsBasement showed how to put such a modem
  on the desktop in place of ModemManager. `t585-mm` follows that idea; none of its code is used.

shannond, `patches`, `t585-mm`, `t585-callaudio` and the SMS code are GPL-2.0-or-later. The GPS receiver and
firmware are MIT, RTKLIB is BSD-2-Clause. Every release has their exact sources in
`t585-modem_*.sources.tar.xz`.
