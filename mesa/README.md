# Mesa

Mesa 26.1.6 from Debian's backports, rebuilt with three patches for the tablet's GPU, a Mali-T830. Firefox
needs them.

| Patch | Author |
|---|---|
| 0001 limit the cache of graphics buffers | Alessandro Fontana |
| 0002 spill registers from the right class | Davide Palma (ElDavo) |
| 0003 number the instructions added after scheduling | shai8tei |

They come from [gtaxlwifi-lineageos](https://github.com/alessandro-fontana/gtaxlwifi-lineageos) and are under
Mesa's MIT license. The images set the cache limit to 64 with `PAN_BO_CACHE_MAX_SIZE`.

`mesa/build.sh out/mesa` builds it and needs an arm64 machine.

In the images, `/etc/apt/preferences.d/mesa-t585` keeps apt from replacing it. Once Debian has the fixes,
delete that file and run `sudo apt update && sudo apt full-upgrade`.
