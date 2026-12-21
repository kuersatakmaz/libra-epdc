// SPDX-License-Identifier: GPL-2.0
/*
 * Copyright (C) 2026 Kuersat Akmaz
 *
 * epdc_wb: the EPDC's working buffer (epdc_wb.h).
 */
#include <kunit/visibility.h>
#include <linux/export.h>
#include <linux/minmax.h>

#include "epdc_dwell.h"
#include "epdc_wb.h"

#define TILE 32 /* walk big rectangles in tiles: the shadow's lines stay in the cache */

static void put(const struct epdc_wb *b, u32 i, u16 e)
{
	b->shadow[i] = e;
	b->wb[i] = e;
}

void epdc_wb_init(const struct epdc_wb *b)
{
	u32 i;

	for (i = 0; i < b->w * b->h; i++) {
		put(b, i, EPDC_WB_WHITE);
		if (b->mark)
			b->mark[i] = 0;
	}
}
EXPORT_SYMBOL_IF_KUNIT(epdc_wb_init);

static bool running_lut(u16 e, u64 running)
{
	u32 lut = EPDC_WB_LUT(e);

	return lut && (running & ((u64)1 << lut));
}

/* the smallest rectangle around box and the pixel x, y */
static struct epdc_rect with_pixel(struct epdc_rect box, u32 x, u32 y)
{
	return epdc_rect_union(box, (struct epdc_rect){ x, y, 1, 1 });
}

struct epdc_merge epdc_wb_merge(const struct epdc_wb *b, const u8 *target, struct epdc_rect want,
				u32 lut, bool full, u64 running)
{
	struct epdc_merge m = { 0 };
	u32 tx, ty, x, y;

	for (ty = want.y; ty < want.y + want.h; ty += TILE)
		for (tx = want.x; tx < want.x + want.w; tx += TILE) {
			u32 x1 = min(tx + TILE, want.x + want.w),
			    y1 = min(ty + TILE, want.y + want.h);

			for (y = ty; y < y1; y++)
				for (x = tx; x < x1; x++) {
					u32 i = y * b->w + x, np = (u32)target[i] >> 4;
					u16 old = b->shadow[i];

					if (running_lut(old, running)) {
						m.busy++;
						continue;
					}
					if (!full && np == EPDC_WB_NP(old))
						continue;
					put(b, i,
					    (u16)(lut << 10 | np << 4 |
						  EPDC_WB_NP(old))); /* table 0 */
					m.changed++;
					m.box = with_pixel(m.box, x, y);
				}
		}
	return m;
}
EXPORT_SYMBOL_IF_KUNIT(epdc_wb_merge);

/* whether the pixel at i is driven by LUT lut through a transition (not white -> white) */
static bool driven(const struct epdc_wb *b, u32 i, u32 lut)
{
	u16 e = b->shadow[i];

	return EPDC_WB_LUT(e) == lut && (EPDC_WB_NP(e) != 15 || EPDC_WB_CP(e) != 15);
}

/* the neighbour at x, y of a pixel LUT lut drives: cleaned if it is white and stays white */
static void halo(const struct epdc_wb *b, u32 x, u32 y, u32 lut, u64 running, struct epdc_merge *m)
{
	u32 i = y * b->w + x;
	u16 e = b->shadow[i];

	if (EPDC_WB_NP(e) != 15)
		return;
	if (EPDC_WB_LUT(e) == lut) {	/* driven itself, or cleaned already */
		if (EPDC_WB_CP(e) != 15 || (e & EPDC_WB_PTS_MASK))
			return;
	} else if (running_lut(e, running)) {
		m->busy++;
		return;
	}
	put(b, i, (u16)(lut << 10 | EPDC_WB_PTS_CLEAN | epdc_wb_idle(15)));
	m->cleaned++;
	m->box = with_pixel(m->box, x, y);
}

struct epdc_merge epdc_wb_halo(const struct epdc_wb *b, struct epdc_rect r, u32 lut, u64 running)
{
	struct epdc_merge m = { 0 };
	u32 x, y;

	for (y = r.y; y < r.y + r.h; y++)
		for (x = r.x; x < r.x + r.w; x++) {
			if (!driven(b, y * b->w + x, lut))
				continue;
			if (x > 0)
				halo(b, x - 1, y, lut, running, &m);
			if (x + 1 < b->w)
				halo(b, x + 1, y, lut, running, &m);
			if (y > 0)
				halo(b, x, y - 1, lut, running, &m);
			if (y + 1 < b->h)
				halo(b, x, y + 1, lut, running, &m);
		}
	return m;
}
EXPORT_SYMBOL_IF_KUNIT(epdc_wb_halo);

/*
 * S35, a pixel of a LUT at its end: update its mark and return what it is owed now.
 * - driven to black (including full black -> black): stamped with now.
 * - driven to gray: mark cleared.
 * - black -> white: owed pulses from its dwell + flash if dose has a curve, else 0.
 * - white -> white with table 1 (pulse or REAGL halo): pays one owed pulse.
 * - gray -> white: nothing owed (waveform shakes it to white).
 */
static u32 debt(const struct epdc_wb *b, u32 x, u32 y, u16 e, u32 now,
		const struct epdc_wb_dose *dose)
{
	u32 i = y * b->w + x;

	if (EPDC_WB_NP(e) == 0) {
		b->mark[i] = epdc_dwell_stamp(now);
		return 0;
	}
	if (EPDC_WB_NP(e) != 15) {
		b->mark[i] = 0;			/* gray: no time kept */
		return 0;
	}
	if (EPDC_WB_CP(e) == 0) {
		u32 age, share;

		if (!dose || !dose->curve) {
			b->mark[i] = 0;
			return 0;
		}
		age = b->mark[i] ? epdc_dwell_age(b->mark[i], now) : EPDC_DWELL_OLD;
		share = epdc_dwell_share(dose->curve, age) + dose->flash;
		b->mark[i] = (u16)epdc_dwell_pulses(x, y, share);
	} else if (EPDC_WB_CP(e) == 15) {
		if ((e & EPDC_WB_PTS_MASK) == EPDC_WB_PTS_CLEAN && b->mark[i])
			b->mark[i]--;
	} else {
		b->mark[i] = 0;
	}
	return b->mark[i];
}

u32 epdc_wb_settle(const struct epdc_wb *b, struct epdc_rect r, u32 lut, u32 now,
		   const struct epdc_wb_dose *dose, u32 *owed)
{
	u32 x, y, n = 0;

	for (y = r.y; y < r.y + r.h; y++)
		for (x = r.x; x < r.x + r.w; x++) {
			u32 i = y * b->w + x;
			u16 e = b->shadow[i];

			if (EPDC_WB_LUT(e) != lut)
				continue;
			put(b, i, epdc_wb_idle(EPDC_WB_NP(e)));
			n++;
			if (b->mark) {
				u32 d = debt(b, x, y, e, now, dose);

				if (dose && owed)
					*owed += d;
			}
		}
	return n;
}
EXPORT_SYMBOL_IF_KUNIT(epdc_wb_settle);

u32 epdc_wb_revert(const struct epdc_wb *b, struct epdc_rect r, u32 lut)
{
	u32 x, y, n = 0;

	for (y = r.y; y < r.y + r.h; y++)
		for (x = r.x; x < r.x + r.w; x++) {
			u32 i = y * b->w + x;
			u16 e = b->shadow[i];

			if (EPDC_WB_LUT(e) != lut)
				continue;
			put(b, i, epdc_wb_idle(EPDC_WB_CP(e)));
			n++;
		}
	return n;
}
EXPORT_SYMBOL_IF_KUNIT(epdc_wb_revert);

struct epdc_merge epdc_wb_pulse(const struct epdc_wb *b, struct epdc_rect r, u32 lut)
{
	struct epdc_merge m = { 0 };
	u32 x, y;

	if (!b->mark)
		return m;
	for (y = r.y; y < r.y + r.h; y++)
		for (x = r.x; x < r.x + r.w; x++) {
			u32 i = y * b->w + x;

			/* at rest in white: no LUT, table 0, NP white (CP: unused at rest) */
			if (!b->mark[i] || (b->shadow[i] & 0xfff0) != EPDC_WB_WHITE)
				continue;
			put(b, i, (u16)(lut << 10 | EPDC_WB_PTS_CLEAN | epdc_wb_idle(15)));
			m.cleaned++;
			m.box = with_pixel(m.box, x, y);
		}
	return m;
}
EXPORT_SYMBOL_IF_KUNIT(epdc_wb_pulse);

void epdc_wb_keep(const struct epdc_wb *b, u32 now, u32 since)
{
	u16 old = epdc_dwell_stamp(now - EPDC_DWELL_OLD);
	u32 i;

	if (!b->mark)
		return;
	for (i = 0; i < b->w * b->h; i++)
		if (b->mark[i] && b->shadow[i] == epdc_wb_idle(0))
			b->mark[i] = since < EPDC_DWELL_OLD ?
				     epdc_dwell_keep(b->mark[i], now) : old;
}
EXPORT_SYMBOL_IF_KUNIT(epdc_wb_keep);
