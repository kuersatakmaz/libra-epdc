#!/bin/sh
# SPDX-License-Identifier: GPL-2.0
# Copyright (C) 2026 Kuersat Akmaz
# The synthetic waveform (synthetic.py) through the driver's own parser (drm/epdc_wave.c,
# unchanged, on the host with a few header stand-ins): usable, all modes and ranges, its name.
set -e
cd "$(dirname "$0")"
T=$(mktemp -d); trap 'rm -rf "$T"' EXIT
mkdir -p "$T/kunit" "$T/linux"
echo '#define EXPORT_SYMBOL_IF_KUNIT(s)' > "$T/kunit/visibility.h"
: > "$T/linux/export.h"
printf '#ifdef __linux__\n#include <asm-generic/errno.h>\n#else\n#include <errno.h>\n#endif\n' > "$T/linux/errno.h"
echo '#include <string.h>' > "$T/linux/string.h"
cat > "$T/linux/unaligned.h" <<'H'
#include <stdint.h>
static inline uint64_t get_unaligned_le64(const void *p)
{
	const uint8_t *b = p;
	uint64_t v = 0;
	int i;

	for (i = 7; i >= 0; i--)
		v = v << 8 | b[i];
	return v;
}
H
printf '#include <stdint.h>\n#include <stdbool.h>\ntypedef uint8_t u8; typedef uint16_t u16; typedef uint32_t u32; typedef uint64_t u64;\n' > "$T/linux/types.h"
cc -Wall -Werror -I"$T" -I../../drm -o "$T/check" check.c ../../drm/epdc_wave.c
python3 synthetic.py "$T/synthetic.fw"
"$T/check" "$T/synthetic.fw"
