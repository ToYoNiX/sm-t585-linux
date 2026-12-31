{
  description = "Mainline Linux for the Samsung Galaxy Tab A 10.1 2016 LTE (SM-T585)";

  inputs.nixpkgs.url = "github:NixOS/nixpkgs/nixpkgs-unstable";

  outputs = { nixpkgs, ... }:
    let
      pkgs = nixpkgs.legacyPackages.x86_64-linux;
      llvm = pkgs.llvmPackages;
      # The lvm program alone, static, for the initramfs and for TWRP. The static lvm2 of nixpkgs has only its library.
      lvm = pkgs.pkgsCross.aarch64-multiplatform-musl.pkgsStatic.lvm2.overrideAttrs {
        outputs = [ "out" ];
        buildPhase = "make -j$NIX_BUILD_CORES tools";
        installPhase = "install -D -m 755 tools/lvm.static $out/bin/lvm";
        postInstall = "";
      };
    in {
      packages.x86_64-linux = {
        inherit lvm;
        lvm-sources = pkgs.runCommand "lvm2_${lvm.version}.sources.tar.xz" { } ''
          mkdir lvm2
          cp ${lvm.src} lvm2/LVM2.${lvm.version}.tgz
          for p in ${pkgs.lib.concatMapStringsSep " " (p: "${p}") lvm.patches}; do cp $p lvm2/$(stripHash $p); done
          tar --sort=name --owner=0 --group=0 --mtime=@1 -cJf $out lvm2
        '';
      };
      devShells.x86_64-linux.default = pkgs.mkShell {
        packages = with pkgs; [
          llvm.clang-unwrapped llvm.lld llvm.llvm
          gnumake bc bison flex perl python3 pahole ccache
          openssl elfutils zlib ncurses pkg-config
          dtc lz4 zstd cpio kmod rsync xz qemu-user
          android-tools heimdall
        ];
        hardeningDisable = [ "all" ];
        # LLVM=1 links the kernel's host tools with a bare lld, which sets no rpath
        HOSTLDFLAGS = "-Wl,-rpath,${pkgs.lib.makeLibraryPath (with pkgs; [ openssl elfutils zlib ])}";
        BUSYBOX = "${nixpkgs.legacyPackages.aarch64-linux.pkgsStatic.busybox}/bin/busybox";
      };
    };
}
