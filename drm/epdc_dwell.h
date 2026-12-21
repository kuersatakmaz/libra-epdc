/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Copyright (C) 2026 Kuersat Akmaz
 *
 * epdc_dwell: what a pixel needs that turns white after it stood black for a while (S35).
 *
 * The panel's waveform drives black -> white with the same pulse whatever the mode, and that
 * pulse brings a pixel the less far the longer it stood black: measured on the Libra 2 with a
 * camera (docs/interface.md S35) it rests below the white around it by nothing
 * after 1 s and by 3.9 % of the luminance after 15 minutes - and stays there, because nothing
 * drives white -> white. GL16's table 1 (white -> white, one frame toward black, two toward
 * white) lifts such a pixel by about 3 %: one pulse evens out a long dwell and overshoots a short
 * one. In between, the pulse goes to a share of the pixels, spread as an ordered dither no eye
 * resolves at 300 ppi. How much is left and how much a pulse lifts depends on the panel and its
 * temperature: the figures are a panel's data (struct epdc_dwell), chosen by its compatible
 * (epdc_hw_panel()).
 *
 * Pure: no hardware, no time and no temperature of its own. Tested by tests/epdc_dwell_test.c.
 */
#ifndef EPDC_DWELL_H
#define EPDC_DWELL_H

#include <linux/kernel.h>
#include <linux/types.h>

/* a share: sixteenths of the pixels that get a pulse; 32: every pixel two */
#define EPDC_DWELL_SHARE_MAX	48

/* from this many seconds of dwell on: this share */
struct epdc_dwell_point {
	u16 seconds;
	u8 share;
};

#define EPDC_DWELL_POINTS	7

/* a panel's curve from a panel temperature on, up to the next curve's (deg C) */
struct epdc_dwell_curve {
	s16 from_celsius;
	struct epdc_dwell_point at[EPDC_DWELL_POINTS];	/* by seconds, rising */
};

/*
 * What was measured on a type of panel: its curves, the coldest first, and the share a cleaning's
 * flash adds for a pixel it brings back from black - the flash (GC16, white through black to
 * white) leaves the white it found brighter than the white it made of black. A panel without
 * such data gets no compensation.
 */
struct epdc_dwell {
	const struct epdc_dwell_curve *curves;
	u32 n;
	u32 flash;
};

extern const struct epdc_dwell epdc_dwell_ed070kh3;

/*
 * The curve of panel data d at celsius: the warmest that starts at or below it, below all of
 * them the coldest. NULL when there is none.
 */
static inline const struct epdc_dwell_curve *epdc_dwell_curve(const struct epdc_dwell *d,
							      int celsius)
{
	u32 i;

	if (!d || !d->n)
		return NULL;
	for (i = d->n - 1; i > 0; i--)
		if (celsius >= d->curves[i].from_celsius)
			break;
	return &d->curves[i];
}

/*
 * the share for a pixel that stood black for seconds, by curve c (NULL: none): between the
 * curve's points in a straight line
 */
static inline u32 epdc_dwell_share(const struct epdc_dwell_curve *c, u32 seconds)
{
	const struct epdc_dwell_point *at;
	u32 i;

	if (!c)
		return 0;
	at = c->at;
	if (seconds <= at[0].seconds)
		return at[0].share;
	for (i = 1; i < EPDC_DWELL_POINTS; i++)
		if (seconds < at[i].seconds)
			return at[i - 1].share + (at[i].share - at[i - 1].share) *
			       (seconds - at[i - 1].seconds) / (at[i].seconds - at[i - 1].seconds);
	return at[EPDC_DWELL_POINTS - 1].share;
}

/* how many pulses the pixel at x, y gets of a share: an ordered dither over 4 x 4 pixels */
static inline u32 epdc_dwell_pulses(u32 x, u32 y, u32 share)
{
	static const u8 bayer[4][4] = {
		{ 0, 8, 2, 10 }, { 12, 4, 14, 6 }, { 3, 11, 1, 9 }, { 15, 7, 13, 5 },
	};

	return share / 16 + (bayer[y & 3][x & 3] < share % 16);
}

/*
 * When a pixel left white, in 16 bits: the low bits of the time in seconds, never 0 (0: no
 * time). Good for 9 hours; epdc_dwell_keep() holds older ones at "long ago".
 */
static inline u16 epdc_dwell_stamp(u32 now)
{
	return (u16)now ? (u16)now : 0xffff;	/* one second early */
}

/* seconds since stamp */
static inline u32 epdc_dwell_age(u16 stamp, u32 now)
{
	return (u16)(now - stamp);
}

#define EPDC_DWELL_OLD	0x8000	/* an age from which a stamp is only "long ago" */

/* stamp, or the stamp of "long ago" if it would soon wrap around */
static inline u16 epdc_dwell_keep(u16 stamp, u32 now)
{
	return epdc_dwell_age(stamp, now) < EPDC_DWELL_OLD ? stamp :
	       epdc_dwell_stamp(now - EPDC_DWELL_OLD);
}

#endif
