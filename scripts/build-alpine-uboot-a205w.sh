#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$ROOT_DIR"

ARCH=arm64
DEFCONFIG=exynos7885-a20_defconfig
OUT="$ROOT_DIR/out"
DIST="$ROOT_DIR/dist/alpine-uboot-a205w"
JOBS="${JOBS:-$(nproc)}"
TOOLCHAIN="$ROOT_DIR/toolchain"

export ARCH
export KBUILD_BUILD_USER="${KBUILD_BUILD_USER:-Eureka-Alpine}"
export KBUILD_BUILD_HOST="${KBUILD_BUILD_HOST:-github-actions}"
export LOCALVERSION="-alpine-uboot-a205w"
export ANDROID_MAJOR_VERSION=r
export PLATFORM_VERSION=11

if [[ ! -x "$TOOLCHAIN/bin/clang" && ! -x "$TOOLCHAIN/bin/clang-14" ]]; then
  echo "Clang toolchain missing at $TOOLCHAIN/bin" >&2
  exit 1
fi

export PATH="$TOOLCHAIN/bin:$PATH"
export LD_LIBRARY_PATH="$TOOLCHAIN/lib:${LD_LIBRARY_PATH:-}"

if [[ -x "$TOOLCHAIN/bin/clang-14" ]]; then
  CC="$TOOLCHAIN/bin/clang-14"
else
  CC="$TOOLCHAIN/bin/clang"
fi

CROSS_COMPILE=aarch64-linux-gnu-
CROSS_COMPILE_ARM32=arm-linux-gnueabi-
COMMON_ARGS=(
  -j"$JOBS"
  O="$OUT"
  ARCH=arm64
  ANDROID_MAJOR_VERSION=r
  LLVM_DIS=llvm-dis
  AR=llvm-ar
  NM=llvm-nm
  LD=ld.lld
  OBJDUMP=llvm-objdump
  STRIP=llvm-strip
  CC="$CC"
  CLANG_TRIPLE=aarch64-linux-gnu-
  CROSS_COMPILE="$CROSS_COMPILE"
  CROSS_COMPILE_ARM32="$CROSS_COMPILE_ARM32"
)

rm -rf "$OUT" "$DIST"
mkdir -p "$OUT" "$DIST"

echo "[1/5] Base Eureka A20 defconfig"
make O="$OUT" ARCH=arm64 ANDROID_MAJOR_VERSION=r "$DEFCONFIG"

echo "[2/5] Merge Alpine/U-Boot fragment"
"$ROOT_DIR/scripts/kconfig/merge_config.sh" -m -O "$OUT" \
  "$OUT/.config" "$ROOT_DIR/configs/alpine/exynos7885-a20-uboot.fragment"
make "${COMMON_ARGS[@]}" olddefconfig

for symbol in CONFIG_BLK_DEV_INITRD CONFIG_RD_GZIP CONFIG_DEVTMPFS CONFIG_DEVTMPFS_MOUNT CONFIG_MMC CONFIG_MMC_BLOCK CONFIG_MMC_DW_EXYNOS CONFIG_EXT4_FS CONFIG_PROC_FS CONFIG_SYSFS CONFIG_TMPFS CONFIG_SERIAL_SAMSUNG_CONSOLE; do
  if ! grep -q "^${symbol}=y$" "$OUT/.config"; then
    echo "Required kernel option is not enabled: $symbol" >&2
    exit 1
  fi
done

echo "[3/5] Build native ARM64 Image, DTB container and all modules"
make "${COMMON_ARGS[@]}" Image dtb.img modules

echo "[4/5] Install modules into staging directory"
make "${COMMON_ARGS[@]}" INSTALL_MOD_PATH="$OUT/modules-root" modules_install

BOOT="$OUT/arch/arm64/boot"
test -s "$BOOT/Image"
test -s "$BOOT/dtb.img"

cp "$BOOT/Image" "$DIST/Image"
cp "$BOOT/dtb.img" "$DIST/dtb.img"
mkdir -p "$DIST/dtb"
find "$BOOT/dts" -type f -name '*.dtb' -exec cp --parents {} "$DIST/dtb/" \; 2>/dev/null || true

if [[ -d "$OUT/modules-root" ]]; then
  tar -C "$OUT/modules-root" -czf "$DIST/modules.tar.gz" .
fi
cp "$OUT/.config" "$DIST/kernel.config"
git rev-parse HEAD > "$DIST/source-commit.txt"
printf 'device=Samsung SM-A205W\nsoc=Exynos7885\narch=arm64\ndefconfig=%s\nboot_protocol=U-Boot booti (Image + initramfs + one raw DTB from dist/dtb/; dtb.img is a packed container)\n' "$DEFCONFIG" > "$DIST/BUILD-INFO.txt"

echo "[5/5] Output summary"
find "$DIST" -maxdepth 3 -type f -printf '%P %s bytes\n' | sort
