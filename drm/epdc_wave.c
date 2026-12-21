// SPDX-License-Identifier: GPL-2.0
/*
 * Copyright (C) 2026 Kuersat Akmaz
 *
 * epdc_wave: the panel's waveform file (epdc_wave.h).
 */
#include <kunit/visibility.h>
#include <linux/errno.h>
#include <linux/export.h>
#include <linux/string.h>
#include <linux/unaligned.h>

#include "epdc_wave.h"

/* the waveform of mode m, range t in the first size bytes of the waveform data: its offset or 0 */
static u64 wave_at(const u8 *wv, u64 size, u32 nm, u32 nt, u32 m, u32 t)
{
	u64 tt, o, n;

	if (m >= nm || t >= nt || 8 * (u64)nm > size)
		return 0;
	tt = get_unaligned_le64(wv + 8 * m);
	if (tt > size || size - tt < 8 * (u64)nt)
		return 0;
	o = get_unaligned_le64(wv + tt + 8 * t);
	if (o > size || size - o < 8)
		return 0;
	n = get_unaligned_le64(wv + o);
	if (n == 0 || n > (size - o - 8) / EPDC_WAVE_FRAME)
		return 0;
	return o;
}

u64 epdc_wave_at(const u8 *wv, const struct epdc_wave_info *wi, u32 m, u32 t)
{
	return wave_at(wv, wi->size, wi->nm, wi->nt, m, t);
}
EXPORT_SYMBOL_IF_KUNIT(epdc_wave_at);

int epdc_wave_parse(const u8 *f, u64 size, struct epdc_wave_info *wi)
{
	const u8 *wv;
	u64 first, avc = 0, acd = 0, xwi = 0, end;
	u32 m, t, xwia;

	if (size < EPDC_WAVE_HEADER + 2)
		return -EINVAL;
	wi->version = f[EPDC_WAVE_OFF_VERSION];
	wi->luts = f[EPDC_WAVE_OFF_LUTS];
	wi->nm = (u32)f[EPDC_WAVE_OFF_MC] + 1;
	wi->nt = (u32)f[EPDC_WAVE_OFF_TRC] + 1;
	wi->awv = f[EPDC_WAVE_OFF_AWV];
	if (wi->version != EPDC_WAVE_LIBRA2)
		return -EPROTONOSUPPORT;
	if (wi->nm <= EPDC_WAVE_GL16)		/* the EPDC would read past the table of modes */
		return -ENODATA;
	if (wi->nt > EPDC_WAVE_MAX_RANGES)
		return -ERANGE;
	wi->data = EPDC_WAVE_HEADER + wi->nt + 1;
	if (size < (u64)wi->data + 8 * (u64)wi->nm + 32)
		return -EINVAL;
	memcpy(wi->bounds, f + EPDC_WAVE_HEADER, wi->nt); /* trc + 1 bytes, as the vendor copies */
	wv = f + wi->data;
	end = size - wi->data;
	xwia = (u32)f[EPDC_WAVE_OFF_XWIA] | (u32)f[EPDC_WAVE_OFF_XWIA + 1] << 8 |
	       (u32)f[EPDC_WAVE_OFF_XWIA + 2] << 16;
	wi->xwi = 0;
	wi->vcd = 0;
	wi->vcd_end = 0;
	first = get_unaligned_le64(wv);
	if (first > 8 * (u64)wi->nm) {		/* extra data behind the table of modes */
		const u8 *x = wv + 8 * wi->nm;

		switch (wi->awv) {
		case 0:
			xwi = xwia ? get_unaligned_le64(x) : 0;
			break;
		case 1:
			avc = get_unaligned_le64(x);
			xwi = xwia ? get_unaligned_le64(x + 8) : 0;
			break;
		case 2:
			acd = get_unaligned_le64(x);
			xwi = xwia ? get_unaligned_le64(x + 16) : 0;
			break;
		case 3:
			avc = get_unaligned_le64(x);
			acd = get_unaligned_le64(x + 8);
			xwi = xwia ? get_unaligned_le64(x + 24) : 0;
			break;
		}
		if (avc > end || acd > end || xwi > end ||
		    (avc && ((acd && acd < avc) || (xwi && xwi < avc))))
			return -ERANGE;
		if (avc)
			end = avc;
		else if (acd)
			end = acd;
		else if (xwi)
			end = xwi;
		if (avc) {
			wi->vcd = avc;
			wi->vcd_end = acd ? acd : xwi ? xwi : size - wi->data;
		}
		wi->xwi = xwi;
	}
	wi->size = end;
	for (m = 0; m < wi->nm; m++)
		for (t = 0; t < wi->nt; t++)
			if (!wave_at(wv, wi->size, wi->nm, wi->nt, m, t))
				return -ERANGE;
	return 0;
}
EXPORT_SYMBOL_IF_KUNIT(epdc_wave_parse);

u32 epdc_wave_frames(const u8 *wv, const struct epdc_wave_info *wi, u32 m, u32 t)
{
	u64 o = epdc_wave_at(wv, wi, m, t);

	return o ? (u32)get_unaligned_le64(wv + o) : 0;
}
EXPORT_SYMBOL_IF_KUNIT(epdc_wave_frames);

u32 epdc_wave_range(const struct epdc_wave_info *wi, int temp)
{
	u32 i;

	if (wi->nt == 0)
		return 0;
	for (i = 0; i + 1 < wi->nt; i++)
		if (temp >= wi->bounds[i] && temp < wi->bounds[i + 1])
			return i;
	if (temp < wi->bounds[0])
		return 0;
	return wi->nt - 1;
}
EXPORT_SYMBOL_IF_KUNIT(epdc_wave_range);

int epdc_wave_name(const u8 *data, u64 size, const struct epdc_wave_info *wi, char *out, u32 len)
{
	const u8 *x;
	u32 l, i;
	u8 chk = 0;

	if (!wi->xwi || wi->xwi >= size)
		return -1;
	x = data + wi->xwi;
	l = x[0];
	if (wi->xwi + l + 2 > size || l > len)
		return -1;
	for (i = 0; i <= l; i++)
		chk += x[i];
	if (chk != x[l + 1])
		return -1;
	memcpy(out, x + 1, l);
	out[l] = 0;
	return (int)l;
}
EXPORT_SYMBOL_IF_KUNIT(epdc_wave_name);

int epdc_wave_vcom_offset(const u8 *vcd, u64 len, u32 nt, u32 m, u32 t)
{
	const u8 *v;
	u64 at = EPDC_WAVE_VCD_ENTRY * ((u64)m * nt + t);
	u8 chk = 0;
	u32 i, v5;

	if (!vcd || at + EPDC_WAVE_VCD_ENTRY > len)
		return 0;
	v = vcd + at;
	for (i = 0; i < EPDC_WAVE_VCD_ENTRY - 1; i++)
		chk += v[i];
	if (chk != v[EPDC_WAVE_VCD_ENTRY - 1])
		return 0;
	v5 = (u32)v[EPDC_WAVE_VCD_V5] | (u32)v[EPDC_WAVE_VCD_V5 + 1] << 8;
	return (v5 & EPDC_WAVE_VCD_SIGN) ? -(int)(v5 & 0x7fff) : (int)(v5 & 0x7fff);
}
EXPORT_SYMBOL_IF_KUNIT(epdc_wave_vcom_offset);
