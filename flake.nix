{
  description = "Mainline Linux for the Samsung Galaxy Tab A 10.1 2016 LTE (SM-T585)";

  inputs.nixpkgs.url = "github:NixOS/nixpkgs/nixpkgs-unstable";

  outputs = { nixpkgs, ... }:
    let
      pkgs = nixpkgs.legacyPackages.x86_64-linux;
      llvm = pkgs.llvmPackages;
    in {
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
