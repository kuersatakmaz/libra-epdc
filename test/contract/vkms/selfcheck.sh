#!/bin/sh
# SPDX-License-Identifier: GPL-2.0
# Copyright (C) 2026 Kuersat Akmaz
# Checks the contract tests themselves against a standard DRM driver: vkms (the kernel's virtual
# KMS driver) in QEMU on x86. Whatever the standard defines - property lookup, dumb buffers, atomic
# commits, TEST_ONLY, rotation, scaling (ERANGE), out-fences, flip events, ACTIVE - has to pass
# there; the rest fails for known reasons (vkms is not our panel: other connector, modes, planes,
# no zpos, no FB_DAMAGE_CLIPS, no EPD_CONTENT).
#
#   test/contract/vkms/selfcheck.sh <linux-source-tree>      (e.g. linux-7.2.9, unpatched)
#
# Needs gcc, make, flex, bison, bc, libelf-dev, libssl-dev, cpio, qemu-system-x86_64.
set -e
LINUX=$(realpath "${1:?the Linux source tree}")
HERE=$(cd "$(dirname "$0")" && pwd)
W=${WORK:-/tmp/libra-epdc-vkms}
mkdir -p "$W/root/dev" "$W/root/proc" "$W/root/sys" "$W/obj"
make -C "$LINUX" O="$W/obj" x86_64_defconfig >/dev/null
"$LINUX/scripts/config" --file "$W/obj/.config" -e DRM -e DRM_VKMS -e DEVTMPFS -e DEVTMPFS_MOUNT -e DEBUG_FS \
	-e BLK_DEV_INITRD -e SYNC_FILE
make -C "$LINUX" O="$W/obj" olddefconfig >/dev/null
make -C "$LINUX" O="$W/obj" -j"$(nproc)" bzImage >"$W/build.log" 2>&1 || { tail -30 "$W/build.log"; exit 1; }
gcc -static -O2 -o "$W/root/init" "$HERE/init.c"
gcc -std=gnu11 -O2 -Wall -Wextra -Werror -static -o "$W/root/contract" "$HERE/../contract.c"
(cd "$W/root" && find . | cpio -o -H newc 2>/dev/null | gzip >"$W/initramfs.gz")
timeout 300 qemu-system-x86_64 -m 1024 -smp 2 -nographic -no-reboot -kernel "$W/obj/arch/x86/boot/bzImage" \
	-initrd "$W/initramfs.gz" -append "console=ttyS0 quiet vkms.enable_overlay=1 panic=-1" 2>&1 |
	grep -E '^(ok|FAIL)|checks failed|CONTRACT-EXIT'
