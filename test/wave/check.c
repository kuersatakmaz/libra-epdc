// SPDX-License-Identifier: GPL-2.0
/* Copyright (C) 2026 Kuersat Akmaz */
/* test/wave/test.sh: the driver's waveform parser (drm/epdc_wave.c, unchanged) on a file */
#include <stdio.h>
#include <stdlib.h>

#include "epdc_wave.h"

int main(int argc, char **argv)
{
	static u8 f[16 << 20];
	struct epdc_wave_info wi;
	FILE *in;
	size_t size;
	char name[256];
	int ret;
	u32 m;

	if (argc < 2) {
		fprintf(stderr, "usage: %s <waveform.fw>\n", argv[0]);
		return 2;
	}
	in = fopen(argv[1], "rb");
	size = in ? fread(f, 1, sizeof(f), in) : 0;
	if (in)
		fclose(in);
	ret = epdc_wave_parse(f, size, &wi);

	if (ret) {
		printf("not usable: %d\n", ret);
		return 1;
	}
	printf("0x%02x, %u modes, %u ranges, luts 0x%02x, range at 25 C: %u\n", wi.version, wi.nm, wi.nt,
	       wi.luts, epdc_wave_range(&wi, 25));
	for (m = 0; m < wi.nm; m++)
		printf("mode %u: %u frames\n", m, epdc_wave_frames(f + wi.data, &wi, m, epdc_wave_range(&wi, 25)));
	if (epdc_wave_name(f + wi.data, size - wi.data, &wi, name, sizeof(name) - 1) < 0)
		return 1;
	printf("name: %s\n", name);
	return 0;
}
