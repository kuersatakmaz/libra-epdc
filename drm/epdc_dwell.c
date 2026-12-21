// SPDX-License-Identifier: GPL-2.0
/*
 * Copyright (C) 2026 Kuersat Akmaz
 *
 * epdc_dwell: the panels' measured data (epdc_dwell.h).
 */
#include <kunit/visibility.h>
#include <linux/export.h>
#include <linux/kernel.h>

#include "epdc_dwell.h"

/*
 * ED070KH3 (Kobo Libra 2, waveform file 0x58), measured with a camera (docs/interface.md S35):
 * what a checkerboard leaves on white after it stood for the dwell
 * (percent of the luminance), and the share that takes it away. The curves change where the
 * panel's waveform changes its black -> white pulse (15 frames below 27 deg C, 13 from there).
 */
static const struct epdc_dwell_curve ed070kh3_curves[] = {
	/*
	 * measured at 24 to 26 deg C (2026-11-12 and -15): 0.0 % after 1 s, 0.5 % after 8 s, 2.2 %
	 * after 30 s, 2.9 to 3.0 % after 90 s, 3.5 % after 5 min, 3.9 % after 15 min, 4.3 % after
	 * 45 min; one pulse lifts a pixel by 1.9 % after 8 s and 2.8 % after 30 s and more
	 */
	{ .from_celsius = 24,
	  .at = { { 2, 0 }, { 8, 4 }, { 30, 13 }, { 90, 17 }, { 300, 21 }, { 900, 23 },
		  { 2700, 24 } } },
	/*
	 * measured at 27 deg C (2026-11-14): 0.5 % after 8 s, 2.0 % after 30 s, 3.3 % after 90 s,
	 * 3.5 % after 5 min; one pulse lifts by 3.0 % after 30 s and 3.4 to 3.7 % after more.
	 * 15 and 45 min: not measured, as much above 5 min as below 27 deg C.
	 */
	{ .from_celsius = 27,
	  .at = { { 2, 0 }, { 8, 4 }, { 30, 11 }, { 90, 14 }, { 300, 16 }, { 900, 18 },
		  { 2700, 19 } } },
};

const struct epdc_dwell epdc_dwell_ed070kh3 = {
	.curves = ed070kh3_curves,
	.n = ARRAY_SIZE(ed070kh3_curves),
	/* a checkerboard removed by a cleaning: 1.3 to 1.7 % left after no dwell at all */
	.flash = 9,
};
EXPORT_SYMBOL_IF_KUNIT(epdc_dwell_ed070kh3);
