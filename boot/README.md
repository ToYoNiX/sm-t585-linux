# Boot image

`boot.img` holds a small loader, the kernel, its device tree and the initramfs. It is the same for every
image.

```sh
boot/build.sh linux out/kernel out/boot.img
```

- **Loader:** Samsung's bootloader starts it in place of a kernel, and it starts Linux. It is built from a
  pinned commit with `loader-patches`, which let it start without Android's `super` partition. It gives the
  kernel 42 MiB of memory; `kernel/build.sh` checks that it fits.
- **`cmdline.txt`:** the kernel's command line.
- **`../initramfs/init`:** looks for the filesystem labelled `t585-root`, on a microSD card first, then in
  the LVM volume `t585/root`, then in the internal storage, and starts it. If there is none, it opens a rescue shell on the USB cable: a serial
  port called "SM-T585 rescue shell".

- **`lvm`:** the program that opens the LVM volume, also used in TWRP to [install to one](../INSTALL.md#b-lvm).
  `nix build .#lvm` builds it, as one static file, from
  [LVM2](https://sourceware.org/lvm2/) with two small patches of nixpkgs. Its source is in every release.

## Credits

- The [loader](https://github.com/alessandro-fontana/android_external_gtaxl-loader) and the boot image tool are by Alessandro Fontana.
- `gtaxl_bootimg.py`, the tool, is from the LineageOS Project, under [Apache-2.0](../LICENSES/Apache-2.0.txt).
- [TWRP](https://twrp.me/samsung/samsunggalaxytaba101lte2016.html) for this tablet, maintained by srgrusso,
  and [Heimdall](https://git.sr.ht/~grimler/Heimdall) are used to install; neither is included here.
