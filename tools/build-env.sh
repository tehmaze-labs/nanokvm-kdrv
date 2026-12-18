#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
# Prepare the Cube's kernel tree for out-of-tree module builds.
# Usage: tools/build-env.sh image | prepare | module <dir> [vars] | shell [cmd...]
# Environment:
#   KCONFIG  kernel config for "prepare", relative to the repository; default
#            the LicheeRV Nano board defconfig of the Sipeed tree, which
#            differs from the NanoKVM image's config only in USB audio
#   KOUT     prepared kernel tree, relative to the repository; default
#            build/kernel
#   HEAVY    command prefix for heavy steps (e.g. a host-CPU lock); default
#            none
set -eu
top=$(cd "$(dirname "$0")/.." && pwd)
heavy=${HEAVY:-}
img=nanokvm-kdrv-build
ksrc=/work/third_party/LicheeRV-Nano-Build/linux_5.10
kcfg=${KCONFIG:-third_party/LicheeRV-Nano-Build/build/boards/sg200x/sg2002_licheervnano_sd/linux/sg2002_licheervnano_sd_defconfig}
kout=/work/${KOUT:-build/kernel}
khost=$top/${KOUT:-build/kernel}
run() {
	docker run --rm -v "$top:/work" -w /work \
		-e ARCH=riscv -e CROSS_COMPILE=riscv64-linux-gnu- "$img" "$@"
}
case "${1:-}" in
image)
	$heavy docker build -t "$img" "$top/tools/docker" ;;
prepare)
	mkdir -p "$khost"
	cp "$top/$kcfg" "$khost/.config"
	# Only a full kernel build writes compile.h; the vendor drivers print its
	# UTS_VERSION. Use the Cube kernel's build stamp.
	mkdir -p "$khost/include/generated"
	cat > "$khost/include/generated/compile.h" <<-EOT
		#define UTS_MACHINE "riscv64"
		#define UTS_VERSION "#46 PREEMPT Thu Apr 17 14:17:49 CST 2025"
		#define LINUX_COMPILE_BY "nanokvm-kdrv"
		#define LINUX_COMPILE_HOST "build"
		#define LINUX_COMPILER "riscv64-linux-gnu-gcc (Debian 10.2.1-6) 10.2.1"
	EOT
	$heavy sh -c "$(printf '%s ' docker run --rm -v "$top:/work" -w /work -e ARCH=riscv -e CROSS_COMPILE=riscv64-linux-gnu- "$img") sh -c '
		cd $ksrc &&
		scripts/config --file $kout/.config --disable LOCALVERSION_AUTO --set-str LOCALVERSION -tag- &&
		make O=$kout CC=/work/tools/riscv64-cc olddefconfig >/dev/null &&
		make O=$kout CC=/work/tools/riscv64-cc -j\$(nproc) modules_prepare &&
		make O=$kout CC=/work/tools/riscv64-cc -s kernelrelease'" ;;
shell)
	shift; run "$@" ;;
module)
	# module <dir relative to the repo> [make variables...]
	shift; d=$1; shift
	$heavy sh -c "$(printf '%s ' docker run --rm -v "$top:/work" -w /work "$img") make -C $kout ARCH=riscv CROSS_COMPILE=riscv64-linux-gnu- CC=/work/tools/riscv64-cc M=/work/$d PWD=/work/$d $*" ;;
*)
	echo "usage: $0 image|prepare|module <dir> [vars]|shell [cmd...]" >&2; exit 2 ;;
esac
