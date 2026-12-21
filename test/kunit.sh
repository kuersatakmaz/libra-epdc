#!/bin/sh
# SPDX-License-Identifier: GPL-2.0
# Copyright (C) 2026 Kuersat Akmaz
# Runs the KUnit tests of the DRM driver (drm/) in QEMU on 32-bit ARM, the device's architecture:
# a copy of the Linux tree (hard links, the original stays untouched) gets drm/ as
# drivers/gpu/drm/libra-epdc and the two lines that hook it in.
#
#   test/kunit.sh <linux-source-tree> [kunit.py run options]     e.g. linux-7.2.9
# KUNIT=build only builds, KUNIT=exec runs what was built (kunit.py's subcommands): on a Mac the
# cross compiler and QEMU are in two images (test/kunit-docker.sh).
#
# Needs arm-linux-gnueabihf-gcc, qemu-system-arm, python3, flex, bison, bc.
set -e
LINUX=$(realpath "${1:?the Linux source tree}")
shift
HERE=$(cd "$(dirname "$0")/.." && pwd)
W=${WORK:-/tmp/libra-epdc-kunit}
mkdir -p "$W"
if [ ! -d "$W/linux" ] || [ "$(cat "$W/linux/.from" 2>/dev/null)" != "$LINUX" ]; then
	rm -rf "$W/linux"
	cp -al "$LINUX" "$W/linux"
	echo "$LINUX" > "$W/linux/.from"
fi
T=$W/linux
rm -rf "$T/drivers/gpu/drm/libra-epdc"
cp -r "$HERE/drm" "$T/drivers/gpu/drm/libra-epdc"
# the hooks, in files of their own (sed -i would write through the hard links into the original)
for f in drivers/gpu/drm/Kconfig drivers/gpu/drm/Makefile; do
	if ! grep -q libra-epdc "$T/$f"; then
		cp --remove-destination "$LINUX/$f" "$T/$f"
		case $f in
		*Kconfig) printf '\nsource "drivers/gpu/drm/libra-epdc/Kconfig"\n' >> "$T/$f" ;;
		*Makefile) printf '\nobj-$(CONFIG_DRM_LIBRA_EPDC) += libra-epdc/\n' >> "$T/$f" ;;
		esac
	fi
done
cd "$T"
exec python3 tools/testing/kunit/kunit.py "${KUNIT:-run}" --arch=arm --cross_compile=arm-linux-gnueabihf- \
	--build_dir="$W/build" --kunitconfig=drivers/gpu/drm/libra-epdc \
	$([ "${KUNIT:-run}" = exec ] || echo --jobs="$(nproc)") "$@"
