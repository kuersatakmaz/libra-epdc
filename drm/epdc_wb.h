/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Copyright (C) 2026 Kuersat Akmaz
 *
 * epdc_wb: the EPDC's working buffer (external, 16 bits per panel pixel;
 * docs/hardware.md, FORMAT = EXTERNAL16, WB_FIELD3 = PTS). Word: LUT[15:10]
 * PTS[9:8] NP[7:4] CP[3:0] - the LUT that drives the pixel (0: none), the transition
 * state (which of the waveform's four tables), the next and the current level. The EPDC
 * only reads it; the driver writes it and keeps a cached copy (shadow) to read from.
 *
 * The pixels come from the target image (epdc_compose): native panel pixels, 8-bit gray, w per
 * line. Pure: no hardware. Tested by tests/epdc_wb_test.c.
 */
#ifndef EPDC_WB_H
#define EPDC_WB_H

#include <linux/types.h>

#include "epdc_rect.h"

struct epdc_dwell_curve;

#define EPDC_WB_LUT(e)		((u16)(e) >> 10)
#define EPDC_WB_NP(e)		(((u16)(e) >> 4) & 0xf)
#define EPDC_WB_CP(e)		((u16)(e) & 0xf)
#define EPDC_WB_WHITE ((u16)0x00f0) /* as the vendor fills the WB: NP white (CP unused) */

/* the word of a pixel at rest at level (0..15): NP = CP = level, no LUT */
static inline u16 epdc_wb_idle(u32 level)
{
	level &= 0xf;
	return level << 4 | level;
}

/*
 * The transition state (bits 9:8): the upper address bits of the waveform's lookup. The Libra 2's
 * file (mode version 0x58) differs between the tables in white -> white only: GL16 table 1 drives
 * it 3 frames late in the update (REAGL's edge cleaning), table 2 the whole way through black (a
 * flash); GC16 tables 1 and 2 leave it alone. Table 0 is the plain one.
 */
#define EPDC_WB_PTS_MASK	((u16)0x0300)
#define EPDC_WB_PTS_CLEAN	((u16)0x0100)	/* table 1 */

struct epdc_wb {
	u16 *wb;	/* what the EPDC reads */
	u16 *shadow;	/* the driver's cached copy: read here, written to both */
	/*
	 * S35, one per pixel, or NULL (no compensation): of a black pixel, when it was last
	 * driven (epdc_dwell_stamp(), 0: unknown, long ago); of a white one, the pulses it is
	 * still owed for its dwell in black; of a gray one nothing.
	 */
	u16 *mark;
	u32 w, h;	/* native panel pixels */
};

/* S35: what the end of an update leaves the pixels owed that it took from black to white */
struct epdc_wb_dose {
	const struct epdc_dwell_curve *curve;	/* the panel's at its temperature; NULL: none */
	u32 flash;				/* a share on top: a cleaning's, else 0 */
};

/* what merging an update did */
struct epdc_merge {
	u32 changed;	/* pixels that now carry the update's LUT ... */
	u32 cleaned; /* ... and those that carry it white -> white with table 1 (REAGL) */
	u32 busy; /* pixels skipped: another LUT still drives them */
	struct epdc_rect box;	/* around the pixels counted in changed and cleaned; empty: none */
};

/* every pixel idle white, as the vendor starts the WB (0x00F0) */
void epdc_wb_init(const struct epdc_wb *b);

/*
 * Merge rectangle want of the target image into the WB for LUT lut (1..63): a pixel gets
 * lut << 10 | new << 4 | old NP (table 0) when full, or when its new level (target >> 4) differs
 * from its NP. A pixel of a running LUT (bit n of running: LUT n) is left alone and counted busy.
 * Marks are untouched here so a revert leaves dwell stamps and pulse debts intact.
 */
struct epdc_merge epdc_wb_merge(const struct epdc_wb *b, const u8 *target, struct epdc_rect want,
				u32 lut, bool full, u64 running);

/*
 * REAGL (GL16), after every rectangle of the update was merged: the pixels of r that LUT lut drives
 * through a transition (not white -> white) give each of their four neighbours that is white, stays
 * white and is no running LUT's table 1 and the LUT - also a neighbour outside r. Such a pixel is
 * never read from the target: only white -> white, never a new level.
 */
struct epdc_merge epdc_wb_halo(const struct epdc_wb *b, struct epdc_rect r, u32 lut, u64 running);

/*
 * LUT lut did not start after all: its pixels in r are at rest where they were - NP = CP, no LUT,
 * table 0. How many.
 */
u32 epdc_wb_revert(const struct epdc_wb *b, struct epdc_rect r, u32 lut);

/*
 * LUT lut finished at time now (seconds): its pixels in r are where it took them - CP = NP, no
 * LUT, table 0. How many.
 * S35: a pixel driven to black (or black -> black) is stamped with now; a white -> white table 1
 * pixel (pulse or REAGL halo) pays one owed pulse; with a dose, a pixel taken from black to white
 * is owed the pulses its dwell asks for (epdc_dwell.h), and *owed grows by remaining debts.
 * Without a dose (NULL) black -> white leaves no debt.
 */
u32 epdc_wb_settle(const struct epdc_wb *b, struct epdc_rect r, u32 lut, u32 now,
		   const struct epdc_wb_dose *dose, u32 *owed);

/*
 * S35, the pulse: every pixel of r that is at rest in white and owed a pulse gets LUT lut, white
 * -> white with table 1 (counted in cleaned). Its debt is decremented when the LUT settles.
 */
struct epdc_merge epdc_wb_pulse(const struct epdc_wb *b, struct epdc_rect r, u32 lut);

/*
 * S35: the black pixels' stamps, kept from running over (every few hours: epdc_dwell_keep()).
 * since: the seconds since they were last kept - from EPDC_DWELL_OLD on a stamp's 16 bits may
 * have run over unseen (the system slept), and every stamp is of long ago.
 */
void epdc_wb_keep(const struct epdc_wb *b, u32 now, u32 since);

#endif
