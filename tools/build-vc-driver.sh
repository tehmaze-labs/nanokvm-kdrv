#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
# Build soph_vc_driver.ko from branch nanokvm/vc-driver against the stock
# modules' export lists (KD-S2, PLAN.md 4.2).
# Needs worktrees build/wt/sipeed (vendor/sipeed-interdrv, with sys, base and
# vcodec built: CHIP_CODE=mars CVIARCH_L=mars) and build/wt/vc-driver (with
# jpeg built: CVIARCH_L=cv181x, only for its export list).
set -eu
top=$(cd "$(dirname "$0")/.." && pwd)
s=build/wt/sipeed/osdrv/interdrv/v2
w=build/wt/vc-driver/osdrv/interdrv/v2
# 5ed7cc28's jpeg Makefile names its module <arch>_jpeg; the stock module and
# the dependency the driver must record are soph_jpeg.
mkdir -p "$top/build/symvers/jpeg"
sed 's|[^[:space:]]*/jpeg/cv181x_jpeg|/work/'"$w"'/jpeg/soph_jpeg|' \
	"$top/$w/jpeg/Module.symvers" > "$top/build/symvers/jpeg/Module.symvers"
sy="/work/$s/sys/Module.symvers /work/$s/base/Module.symvers"
sy="$sy /work/$s/vcodec/Module.symvers /work/build/symvers/jpeg/Module.symvers"
exec "$top/tools/build-env.sh" module "$w/cvi_vc_drv" CVIARCH_L=mars \
	"KBUILD_EXTRA_SYMBOLS='$sy'"
