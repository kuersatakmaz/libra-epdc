/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Copyright (C) 2026 Kuersat Akmaz
 *
 * epdc_hw: the EPDC's registers, exactly as the vendor driver programs them
 * (docs/hardware.md, sections 1-3 and 5): the panel's timing, the basic setup, an
 * update, the handover of the working buffer, the interrupts. Registers only: clocks, supplies,
 * XON and the temperature are epdc_power's.
 *
 * Tested by tests/epdc_hw_test.c against a register block in memory and the vendor's values.
 */
#ifndef EPDC_HW_H
#define EPDC_HW_H

#include <linux/atomic.h>
#include <linux/types.h>

#include "epdc_rect.h"

struct epdc_dwell;

/* a panel's timing, as the vendor's panel_modes[] entry (spec section 1), and its measured data */
struct epdc_hw_panel {
	const char *compatible;		/* the device tree's panel node */
	const char *name;		/* the panel's waveform file: imx/epdc/epdc_<name>.fw */
	u32 xres, yres, pixclock, hz;
	u32 left_margin, right_margin, upper_margin, lower_margin, hsync_len, vsync_len;
	u32 vscan_holdoff, sdoed_width, sdoed_delay, sdoez_width, sdoez_delay;
	u32 gdclk_hp_offs, gdsp_offs, gdoe_offs, gdclk_offs, num_ce;
	const struct epdc_dwell *dwell;	/* S35: what was measured on it; NULL: nothing */
};

/* the panel of that compatible, NULL when the driver does not know its timing */
const struct epdc_hw_panel *epdc_hw_panel(const char *compatible);

/* how the EPDC took an update over (epdc_hw_handoff) */
enum epdc_hw_handoff {
	EPDC_HW_WB_COMPLETE,	/* WB_CMPLT */
	EPDC_HW_WB_BUSY_ENDED,	/* WB_BUSY seen, then clear */
	EPDC_HW_TIMED_OUT,
	EPDC_HW_LUT_ENDED,	/* its LUT already done */
	EPDC_HW_LUT_STARTED,	/* its LUT active, WB_BUSY clear */
	EPDC_HW_HANDOFFS
};

struct epdc_hw {
	void __iomem *regs;
	const struct epdc_hw_panel *panel;
	u32 sddo_width;			/* 8 or 16: the data bus to the panel */
	bool pts; /* the waveform has transition states (header bits 0xC): WB_FIELD3 */
	u64 wave, wb; /* bus addresses of the waveform data and the working buffer */
	u32 version;			/* EPDC_VERSION, read by epdc_hw_init_settings() */
	u32 handoffs[EPDC_HW_HANDOFFS];	/* how updates were taken over */
	u32 handoff_max_us;
};

/*
 * The basic setup (vendor: epdc_init_settings() in standard mode): reset, then every register of
 * spec section 2, the range temp in EPDC_TEMP. The clocks must run. May sleep. 0, or -ETIMEDOUT:
 * the EPDC did not come out of its reset (the registers are written all the same, as the vendor
 * does; the caller does not use the panel).
 */
int epdc_hw_init_settings(struct epdc_hw *h, u32 temp);

/* the clock gate of the EPDC closed or open (vendor: part of epdc_powerdown / epdc_powerup) */
void epdc_hw_gate(struct epdc_hw *h, bool closed);

/*
 * An update (vendor: epdc_submit_update() in standard mode): r in native pixels on LUT lut in mode,
 * full participation or not, temperature range temp. Its LUT's interrupt is enabled.
 */
void epdc_hw_submit(struct epdc_hw *h, u32 lut, u32 mode, bool full, struct epdc_rect r, u32 temp);

/*
 * A fixed-level full update (INIT, spec section 3): every pixel of r to level on LUT lut in mode,
 * temperature range temp. Its LUT's interrupt is enabled.
 */
void epdc_hw_submit_fixed(struct epdc_hw *h, u32 lut, u32 mode, struct epdc_rect r, u8 level,
			  u32 temp);

/*
 * Wait until the EPDC has taken the update on LUT lut over (the working buffer read), at most
 * 200 ms; done: LUTs known to have ended (re-read on each poll; NULL: none). How, counted in
 * h->handoffs. Sleeps.
 */
enum epdc_hw_handoff epdc_hw_handoff(struct epdc_hw *h, u32 lut, const atomic64_t *done);

/*
 * wait until LUT lut runs no more, at most timeout_us (polled every 20 ms): 0 or -ETIMEDOUT.
 * Sleeps.
 */
int epdc_hw_wait_lut(struct epdc_hw *h, u32 lut, unsigned long timeout_us);

/*
 * the interrupt: the LUTs that ended (their interrupts masked and cleared); *underrun: TCE underrun
 */
u64 epdc_hw_ack(struct epdc_hw *h, bool *underrun);

/* the LUTs running, and those ended but not acknowledged */
u64 epdc_hw_active(struct epdc_hw *h);

#endif
