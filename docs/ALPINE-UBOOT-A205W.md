# Alpine Linux on U-Boot — Samsung SM-A205W

This build target compiles the Eureka downstream 4.4.302-p6 kernel for the
Exynos 7885 Galaxy A20 and adds the built-in facilities needed by an Alpine
initramfs to discover eMMC, mount an ext4 filesystem, and create device nodes.

## Build

Run GitHub Actions → **Build Eureka downstream kernel for Alpine U-Boot** on
branch `feature/alpine-uboot-a205w`.

The workflow uses the existing Eureka A20 defconfig and merges
`configs/alpine/exynos7885-a20-uboot.fragment`. It does not create or flash an
Android boot image and does not write to device partitions.

## Artifacts

- `Image`: native ARM64 Linux kernel for U-Boot `booti`.
- `dtb/`: individual raw DTB files. Select the DTB matching the SM-A205W
  hardware. The custom virtual-boot DTB may be used instead if it is the
  validated board description for the current boot path.
- `dtb.img`: packed DTB container produced by the Eureka build system; it is
  not a substitute for a raw FDT argument to `booti`.
- `modules.tar.gz`: modules installed for this exact kernel build.
- `kernel.config`: final merged kernel configuration.

The Alpine initramfs is supplied separately at boot time. It is responsible
for mounting the existing userdata filesystem and locating the Alpine rootfs;
the kernel build does not repartition, format, or flash storage.

## U-Boot handoff shape

Load the kernel, gzip-compressed Alpine initramfs, and one raw DTB into
non-overlapping RAM regions, then use the U-Boot ARM64 boot command:

```sh
booti ${kernel_addr_r} ${ramdisk_addr_r}:${ramdisk_size} ${fdt_addr_r}
```

Set the kernel command line for the actual UART and initramfs implementation.
For the currently used A20 UART2 path, the known console parameters are:

```text
console=ttySAC2,115200 earlycon=exynos4210_serial,0x13820000
```

Do not pass a guessed `root=` device: the Alpine initramfs must mount the
existing userdata partition and perform its own rootfs handoff. Ensure that
the initramfs and DTB addresses do not overlap the kernel, framebuffer, or
reserved firmware memory.

## Scope

This target is for native U-Boot loading of `Image + initramfs + raw DTB`.
It intentionally does not enable EFI as a requirement and does not produce
an Android flashable ZIP. A successful GitHub build proves compilation and
artifact generation only; hardware boot still requires testing on the A205W.
