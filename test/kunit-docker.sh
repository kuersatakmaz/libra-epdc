#!/bin/sh
# SPDX-License-Identifier: GPL-2.0
# Copyright (C) 2026 Kuersat Akmaz
# test/kunit.sh on a Mac, for the maintainer's setup: it expects two local Docker images that are
# not part of this repository - the kernel is built in
# kobo-mainline-build (the cross compiler) and run in kobo-qemu-dev with its own
# qemu-system-arm; the Linux tree and the build stay in the Docker volume kobo-qemu.
#
#   test/kunit-docker.sh [kunit.py options]      KVER=7.2.9 (default)
set -e
HERE=$(cd "$(dirname "$0")/.." && pwd)
L=/q/mainline/linux-${KVER:-7.2.9}
LOG=$(mktemp)
docker run --rm -v kobo-qemu:/q -v "$HERE":/e:ro -e WORK=/q/kunit-work -e KUNIT=build kobo-mainline-build \
	sh /e/test/kunit.sh "$L" "$@" > "$LOG" 2>&1 || { cat "$LOG"; rm -f "$LOG"; exit 1; }
tail -3 "$LOG"; rm -f "$LOG"
docker run --rm -v kobo-qemu:/q -v "$HERE":/e:ro -e WORK=/q/kunit-work -e KUNIT=exec kobo-qemu-dev \
	sh -c 'PATH=/q/build:$PATH exec sh /e/test/kunit.sh "$0" "$@"' "$L" "$@"
