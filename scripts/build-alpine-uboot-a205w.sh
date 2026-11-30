#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$ROOT_DIR"

# This target is a raw ARM64 Image loaded by U-Boot booti, not a Linux EFI stub.
# Restore the standard ARM64 Image header instead of forcing the PE entry symbol.
sed -i 's|^#if 1 /\* Alpine A205W: always emit the EFI PE/COFF header \*/|#ifdef CONFIG_EFI|' \
  arch/arm64/kernel/head.S
if grep -q '^#if 1 /\* Alpine A205W: always emit the EFI PE/COFF header \*/' arch/arm64/kernel/head.S; then
  echo "Forced EFI PE header remains in ARM64 head.S" >&2
  exit 1
fi

OUT="$ROOT_DIR/out"
DIST="$ROOT_DIR/dist/alpine-uboot-a205w"
JOBS="${JOBS:-$(nproc)}"
DEFCONFIG=exynos7885-a20_defconfig
COMMON_ARGS=(
  O="$OUT"
  ARCH=arm64
  LLVM=1
  CROSS_COMPILE=aarch64-linux-gnu-
  CROSS_COMPILE_ARM32=arm-linux-gnueabi-
)

export ARCH=arm64
export ANDROID_MAJOR_VERSION=r
export KBUILD_BUILD_USER=Eureka-Alpine
export KBUILD_BUILD_HOST=github-actions
export LOCALVERSION=-alpine-uboot-a205w

rm -rf "$OUT" "$DIST"
mkdir -p "$OUT" "$DIST"

echo "[1/5] Configure the complete Eureka A20 downstream kernel"
make "${COMMON_ARGS[@]}" "$DEFCONFIG"

echo "[2/5] Merge Alpine userspace requirements"
"$ROOT_DIR/scripts/kconfig/merge_config.sh" -m -O "$OUT" \
  "$OUT/.config" "$ROOT_DIR/configs/alpine/exynos7885-a20-uboot.fragment"
make "${COMMON_ARGS[@]}" olddefconfig

for symbol in CONFIG_BLK_DEV_INITRD CONFIG_RD_GZIP CONFIG_DEVTMPFS CONFIG_DEVTMPFS_MOUNT CONFIG_MMC CONFIG_MMC_BLOCK CONFIG_MMC_DW_EXYNOS CONFIG_EXT4_FS CONFIG_PROC_FS CONFIG_SYSFS CONFIG_TMPFS CONFIG_SERIAL_SAMSUNG_CONSOLE; do
  grep -q "^${symbol}=y$" "$OUT/.config" || {
    echo "Required kernel option is not enabled: $symbol" >&2
    exit 1
  }
done

echo "[3/5] Build native ARM64 kernel, compressed image, DTBs and modules"
make "${COMMON_ARGS[@]}" -j"$JOBS" Image Image.gz dtbs modules

BOOT="$OUT/arch/arm64/boot"
test -s "$BOOT/Image"
test -s "$OUT/vmlinux"
test -s "$OUT/System.map"

echo "[4/5] Package raw DTBs and matching kernel modules"
mkdir -p "$DIST/dtb" "$DIST/modules"
cp "$BOOT/Image" "$DIST/Image"
cp "$BOOT/Image.gz" "$DIST/Image.gz"
cp "$OUT/vmlinux" "$DIST/vmlinux"
cp "$OUT/System.map" "$DIST/System.map"
cp "$OUT/.config" "$DIST/kernel.config"

if [[ ! -d "$BOOT/dts" ]]; then
  echo "Kernel DTB output directory is missing" >&2
  exit 1
fi
find "$BOOT/dts" -type f -name '*.dtb' -print -quit | grep -q . || {
  echo "No raw DTB was generated" >&2
  exit 1
}
find "$BOOT/dts" -type f -name '*.dtb' -exec cp --parents {} "$DIST/dtb/" \;
find "$BOOT/dts" -type f -name '*.dtbo' -exec cp --parents {} "$DIST/dtb/" \; 2>/dev/null || true

make "${COMMON_ARGS[@]}" -j"$JOBS" \
  INSTALL_MOD_PATH="$DIST/modules" modules_install

git rev-parse HEAD > "$DIST/source-commit.txt"
{
  echo "Project: Eureka Kernel"
  echo "Device: Samsung SM-A205W / Exynos7885"
  echo "Kernel: downstream 4.4.302-p6"
  echo "Defconfig: $DEFCONFIG + Alpine U-Boot fragment"
  echo "Architecture: ARM64"
  echo "Bootloader chain: EDK2 -> U-Boot EFI application -> Linux"
  echo "Linux boot protocol: U-Boot booti (raw Image + initramfs + raw FDT)"
  echo "EFI stub: not required"
  echo "Root filesystem: Alpine Linux on existing userdata filesystem"
  sha256sum "$DIST/Image" "$DIST/Image.gz"
} | tee "$DIST/BUILD-INFO.txt"

tar -czf "$ROOT_DIR/eureka-a205w-alpine-uboot.tar.gz" -C "$DIST" .
sha256sum "$ROOT_DIR/eureka-a205w-alpine-uboot.tar.gz"

echo "[5/5] Build artifacts"
find "$DIST" -type f -printf '%P %s bytes\n' | sort
