#!/bin/sh
# SPDX-License-Identifier: GPL-2.0
# Copyright (C) 2026 Kuersat Akmaz
# Checks the driver as a contribution to Linux would be checked: a series of two patches against a
# Linux tree - the device tree binding on its own (Documentation/devicetree/bindings/
# submitting-patches.rst), then the driver with its hooks (Kconfig, Makefile, the boot parameters in
# kernel-parameters.txt, MAINTAINERS; integration/0001-drm-hook-libra-epdc.patch) - and runs
# scripts/checkpatch.pl --strict on each. Exit 1 on any error, warning or check.
#
#   test/submission.sh <linux-source-tree> [<hook patch>]    e.g. linux-7.2.9
#
# The patches are left in $WORK (default /tmp/libra-epdc-submission). Without a Signed-off-by:
# that is the submitter's to add (checkpatch runs with --no-signoff).
set -e
LINUX=$(realpath "${1:?the Linux source tree}")
HERE=$(cd "$(dirname "$0")/.." && pwd)
HOOKS=$(realpath "${2:-$HERE/integration/0001-drm-hook-libra-epdc.patch}")
W=${WORK:-/tmp/libra-epdc-submission}
BINDING=Documentation/devicetree/bindings/display/imx/fsl,imx6sll-epdc.yaml
rm -rf "$W"
mkdir -p "$W/a" "$W/b"

# the files the hooks touch, before and after
for f in $(sed -n 's@^+++ b/\([^[:space:]]*\).*@\1@p' "$HOOKS"); do
	mkdir -p "$W/a/$(dirname "$f")" "$W/b/$(dirname "$f")"
	cp "$LINUX/$f" "$W/a/$f"
	cp "$LINUX/$f" "$W/b/$f"
done
(cd "$W/b" && patch -s -p1 < "$HOOKS")
mkdir -p "$W/b/drivers/gpu/drm/libra-epdc" "$W/b/$(dirname "$BINDING")"
cp -r "$HERE/drm/." "$W/b/drivers/gpu/drm/libra-epdc/"
cp "$HERE/bindings/display/imx/fsl,imx6sll-epdc.yaml" "$W/b/$BINDING"

header() {	# From, Subject and the description of a patch
	printf 'From: libra-epdc <libra-epdc@invalid>\nSubject: [PATCH %s] %s\n\n%s\n---\n' "$1" "$2" "$3"
}
diffs() {	# the diff of the paths given, new files included
	(cd "$W" && for p in "$@"; do diff -uN "a/$p" "b/$p" || true; done)
}

{
	header 1/2 "dt-bindings: display: imx: Add i.MX6SLL EPDC" \
"Add the binding of the Electrophoretic Display Controller of the i.MX6SLL,
with the e-ink panel it drives as a child node."
	diffs "$BINDING"
} > "$W/0001-binding.patch"

{
	header 2/2 "drm: Add libra-epdc, a driver for the i.MX6SLL EPDC" \
"Add a DRM/KMS driver for the Electrophoretic Display Controller of the
i.MX6SLL (Kobo Libra 2). Programs say what an area of a plane shows with
the plane property EPD_CONTENT; the driver chooses waveforms and cleaning
updates itself. Document the boot parameters with which the boot loader
hands over the panel's waveform."
	diffs $(cd "$W/b" && find drivers/gpu/drm/libra-epdc -type f | sort) \
		$(sed -n 's@^+++ b/\([^[:space:]]*\).*@\1@p' "$HOOKS")
} > "$W/0002-driver.patch"

# each patch against the tree with the ones before it: the driver's compatibles are documented by
# the binding of patch 1 (a copy of the tree with hard links, the original stays untouched)
cp -al "$LINUX" "$W/tree"
fail=0
for p in "$W"/000*.patch; do
	out=$(cd "$W/tree" && perl scripts/checkpatch.pl --strict --no-signoff --terse "$p" || true)
	echo "$(basename "$p"): ${out:-no problems}"
	mkdir -p "$W/tree/$(dirname "$BINDING")"
	cp --remove-destination "$W/b/$BINDING" "$W/tree/$BINDING"
	if printf '%s\n' "$out" | grep -q -E '(ERROR|WARNING|CHECK):'; then
		printf '%s\n' "$out" | grep -E '(ERROR|WARNING|CHECK):'
		fail=1
	fi
done
exit $fail
