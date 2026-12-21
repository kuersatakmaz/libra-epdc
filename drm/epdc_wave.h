/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Copyright (C) 2026 Kuersat Akmaz
 *
 * epdc_wave: the panel's waveform file - checked before the panel is ever driven with it.
 *
 * The file (E Ink .wbf as the i.MX takes it, "epdc_<panel>.fw"): a 48-byte header - wi0..wi6, at 28
 * xwia:24 cs1:8, at 32 wmta:24 fvsn:8, then the bytes luts (36), mc (37: modes - 1), trc (38:
 * temperature ranges - 1), awv (39: which extra data follow), eb, sb, ..., cs2 (47); the mode
 * version at 0x10; then trc + 2 bytes of temperature bounds; then the waveform data the EPDC reads
 * (EPDC_WVADDR): u64 offsets of the modes, per mode u64 offsets of its temperature ranges, per
 * waveform a u64 frame count and 512-byte frames. Behind the modes' table, as awv says, offsets of
 * the voltage control data (avc), the algorithm control data (acd) and the extra waveform
 * information (xwi, a name with a checksum); the EPDC gets the data only up to the first of them.
 *
 * Pure: no hardware, no allocation. Tested by tests/epdc_wave_test.c.
 */
#ifndef EPDC_WAVE_H
#define EPDC_WAVE_H

#include <linux/types.h>

#define EPDC_WAVE_HEADER	48
#define EPDC_WAVE_FRAME		512
#define EPDC_WAVE_LIBRA2	0x58	/* the mode version whose modes this driver knows */
#define EPDC_WAVE_MAX_RANGES	32

/* byte offsets inside the 48-byte waveform file header and 16-byte VCD entries */
#define EPDC_WAVE_OFF_VERSION	0x10
#define EPDC_WAVE_OFF_XWIA	28
#define EPDC_WAVE_OFF_LUTS	36
#define EPDC_WAVE_OFF_MC	37	/* mode count minus 1 */
#define EPDC_WAVE_OFF_TRC	38	/* temperature range count minus 1 */
#define EPDC_WAVE_OFF_AWV	39	/* extra-data layout behind the mode table */
#define EPDC_WAVE_VCD_ENTRY	16
#define EPDC_WAVE_VCD_V5	10	/* VCOM offset (sign-magnitude, 3125 uV steps) */
#define EPDC_WAVE_VCD_SIGN	0x8000

/* the modes of a mode-version-0x58 file (Kobo Libra 2) */
enum epdc_wave_mode {
	EPDC_WAVE_INIT = 0,
	EPDC_WAVE_DU = 1,
	EPDC_WAVE_GC16 = 2,
	EPDC_WAVE_GL16 = 3,
	EPDC_WAVE_GLR16 = 4,
	EPDC_WAVE_A2 = 6,
};

struct epdc_wave_info {
	u32 nm, nt;				/* modes, temperature ranges */
	/* lower bound of each range, deg C, as the vendor copies them */
	u8 bounds[EPDC_WAVE_MAX_RANGES];
	u32 data;				/* where the waveform data start in the file */
	u64 size;				/* bytes of waveform data the EPDC gets */
	u64 xwi, vcd, vcd_end;			/* offsets in the waveform data, 0: none */
	u8 version, luts, awv;
};

/*
 * Check the file f of size bytes and find its parts. 0, or a negative error:
 * -EINVAL (cut off), -EPROTONOSUPPORT (another mode version: its modes are unknown), -ENODATA
 * (fewer modes than the driver drives: INIT, GC16, GL16), -ERANGE (an offset or a frame count
 * outside the data).
 */
int epdc_wave_parse(const u8 *f, u64 size, struct epdc_wave_info *wi);

/*
 * the waveform of mode m in range t within the waveform data wv: its offset, 0 if it does not fit
 */
u64 epdc_wave_at(const u8 *wv, const struct epdc_wave_info *wi, u32 m, u32 t);

/* frames of mode m in range t, 0 if there is no such waveform */
u32 epdc_wave_frames(const u8 *wv, const struct epdc_wave_info *wi, u32 m, u32 t);

/*
 * The temperature range of temp (deg C), as the vendor's mxc_epdc_fb_get_temp_index(): the first i
 * with bounds[i] <= temp < bounds[i + 1]; below the first bound 0, otherwise the last range.
 */
u32 epdc_wave_range(const struct epdc_wave_info *wi, int temp);

/*
 * The extra waveform information (the waveform's name) into out (len + 1 bytes); its length, or -1
 * when there is none or its checksum is wrong. data: the waveform data, size: all of them.
 */
int epdc_wave_name(const u8 *data, u64 size, const struct epdc_wave_info *wi, char *out, u32 len);

/*
 * The VCOM offset the voltage control data (vcd: len bytes, 16 per mode and range) give for mode m,
 * range t: vendor v5, in steps of 3125 uV, bit 15 the sign; 0 when there are none or the checksum
 * is wrong.
 */
int epdc_wave_vcom_offset(const u8 *vcd, u64 len, u32 nt, u32 m, u32 t);

#endif
