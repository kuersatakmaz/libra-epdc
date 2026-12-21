// SPDX-License-Identifier: GPL-2.0
/*
 * Copyright (C) 2026 Kuersat Akmaz
 *
 * epdc_hw: the EPDC's registers, exactly as the vendor driver programs them (epdc_hw.h). Each
 * function names its place in docs/hardware.md and in the vendor driver (V).
 */
#include <kunit/visibility.h>
#include <linux/bitfield.h>
#include <linux/delay.h>
#include <linux/export.h>
#include <linux/io.h>
#include <linux/iopoll.h>
#include <linux/ktime.h>
#include <linux/string.h>

#include "epdc_dwell.h"
#include "epdc_hw.h"
#include "epdc_regs.h"

/* spec section 1: ED070KH3 (Kobo Libra 2), V ed070kh3_mode and panel_modes[] "Kobo Libra 2" */
static const struct epdc_hw_panel panels[] = {
	{ .compatible = "eink,ed070kh3",
	  .name = "20210422_ED070KH3",
	  .xres = 1680, .yres = 1264, .pixclock = 120000000, .hz = 85,
	  .left_margin = 24, .right_margin = 200, .upper_margin = 4, .lower_margin = 14,
	  .hsync_len = 36, .vsync_len = 1,
	  .vscan_holdoff = 4, .sdoed_width = 10, .sdoed_delay = 20, .sdoez_width = 10,
	  .sdoez_delay = 20, .gdclk_hp_offs = 912, .gdsp_offs = 611, .gdoe_offs = 0,
	  .gdclk_offs = 59, .num_ce = 1,
	  .dwell = &epdc_dwell_ed070kh3 },
};

const struct epdc_hw_panel *epdc_hw_panel(const char *compatible)
{
	u32 i;

	for (i = 0; compatible && i < ARRAY_SIZE(panels); i++)
		if (!strcmp(compatible, panels[i].compatible))
			return &panels[i];
	return NULL;
}
EXPORT_SYMBOL_IF_KUNIT(epdc_hw_panel);

static u32 rd(struct epdc_hw *h, u32 reg)
{
	return readl(h->regs + reg);
}

static void wr(struct epdc_hw *h, u32 reg, u32 val)
{
	writel(val, h->regs + reg);
}

/* spec section 2 (V epdc_init_settings() in standard mode) */
int epdc_hw_init_settings(struct epdc_hw *h, u32 temp)
{
	const struct epdc_hw_panel *p = h->panel;
	u32 v, num_ce = p->num_ce ? p->num_ce : 1;
	int ret;

	h->version = rd(h, EPDC_VERSION);

	/* reset, then the clock gate open (V waits without a limit, here 10 ms each) */
	wr(h, EPDC_CTRL_SET, EPDC_CTRL_SFTRST);
	ret = readl_poll_timeout(h->regs + EPDC_CTRL, v, v & EPDC_CTRL_CLKGATE, 50, 10000);
	wr(h, EPDC_CTRL_CLEAR, EPDC_CTRL_SFTRST);
	wr(h, EPDC_CTRL_CLEAR, EPDC_CTRL_CLKGATE);
	if (!ret)
		ret = readl_poll_timeout(h->regs + EPDC_CTRL, v,
					 !(v & (EPDC_CTRL_SFTRST | EPDC_CTRL_CLKGATE)), 50, 10000);

	v = rd(h, EPDC_CTRL);
	v &= ~EPDC_CTRL_UPD_DATA_SWIZZLE_MASK;
	v |= EPDC_CTRL_UPD_DATA_SWIZZLE_ALL_BYTES_SWAP;
	v &= ~EPDC_CTRL_LUT_DATA_SWIZZLE_MASK;
	v |= EPDC_CTRL_LUT_DATA_SWIZZLE_NO_SWAP;
	wr(h, EPDC_CTRL_SET, v);

	wr(h, EPDC_FORMAT, EPDC_FORMAT_TFT_PIXEL_FORMAT_2BIT | EPDC_FORMAT_WB_TYPE_WB_EXTERNAL16 |
	   EPDC_FORMAT_BUF_PIXEL_FORMAT_P4N |
	   FIELD_PREP(EPDC_FORMAT_DEFAULT_TFT_PIXEL_MASK, 0x0));

	v = 0;
	if (h->pts)		/* V: WAVEFORM_HDR_LUT_ADVANCED_ALGO_MASK */
		v = FIELD_PREP(EPDC_WB_FIELD_USAGE_MASK, EPDC_WB_FIELD_USAGE_PTS) |
		    FIELD_PREP(EPDC_WB_FIELD_FROM_MASK, 0x8) |
		    FIELD_PREP(EPDC_WB_FIELD_TO_MASK, 0x8) |
		    FIELD_PREP(EPDC_WB_FIELD_LEN_MASK, 0x1);
	wr(h, EPDC_WB_FIELD3, v);

	/* the EPDC first on the bus, levels 0/255/254 (the 16-bit bus must not run dry) */
	wr(h, EPDC_FIFOCTRL, EPDC_FIFOCTRL_ENABLE_PRIORITY |
	   FIELD_PREP(EPDC_FIFOCTRL_FIFO_INIT_LEVEL_MASK, 0) |
	   FIELD_PREP(EPDC_FIFOCTRL_FIFO_H_LEVEL_MASK, 255) |
	   FIELD_PREP(EPDC_FIFOCTRL_FIFO_L_LEVEL_MASK, 254));

	wr(h, EPDC_TEMP, temp);
	wr(h, EPDC_RES, (p->yres << EPDC_RES_VERTICAL_OFFSET) | p->xres);

	v = FIELD_PREP(EPDC_TCE_CTRL_VSCAN_HOLDOFF_MASK, p->vscan_holdoff);
	if (h->sddo_width == 16)
		v |= EPDC_TCE_CTRL_PIXELS_PER_SDCLK_8 | EPDC_TCE_CTRL_SDDO_WIDTH_16BIT;
	else
		v |= EPDC_TCE_CTRL_PIXELS_PER_SDCLK_4;
	wr(h, EPDC_TCE_CTRL, v);

	/* V epdc_set_horizontal_timing(left, right, hsync, hsync) */
	wr(h, EPDC_TCE_HSCAN1,
	   FIELD_PREP(EPDC_TCE_HSCAN1_LINE_SYNC_WIDTH_MASK, p->hsync_len) |
	   FIELD_PREP(EPDC_TCE_HSCAN1_LINE_SYNC_MASK, p->hsync_len));
	wr(h, EPDC_TCE_HSCAN2,
	   FIELD_PREP(EPDC_TCE_HSCAN2_LINE_BEGIN_MASK, p->left_margin) |
	   FIELD_PREP(EPDC_TCE_HSCAN2_LINE_END_MASK, p->right_margin));
	/* V epdc_set_vertical_timing(upper, lower, vsync) */
	wr(h, EPDC_TCE_VSCAN,
	   FIELD_PREP(EPDC_TCE_VSCAN_FRAME_BEGIN_MASK, p->upper_margin) |
	   FIELD_PREP(EPDC_TCE_VSCAN_FRAME_END_MASK, p->lower_margin) |
	   FIELD_PREP(EPDC_TCE_VSCAN_FRAME_SYNC_MASK, p->vsync_len));

	wr(h, EPDC_TCE_OE,
	   FIELD_PREP(EPDC_TCE_OE_SDOED_WIDTH_MASK, p->sdoed_width) |
	   FIELD_PREP(EPDC_TCE_OE_SDOED_DLY_MASK, p->sdoed_delay) |
	   FIELD_PREP(EPDC_TCE_OE_SDOEZ_WIDTH_MASK, p->sdoez_width) |
	   FIELD_PREP(EPDC_TCE_OE_SDOEZ_DLY_MASK, p->sdoez_delay));
	wr(h, EPDC_TCE_TIMING1, 0);
	wr(h, EPDC_TCE_TIMING2,
	   FIELD_PREP(EPDC_TCE_TIMING2_GDCLK_HP_MASK, p->gdclk_hp_offs) |
	   FIELD_PREP(EPDC_TCE_TIMING2_GDSP_OFFSET_MASK, p->gdsp_offs));
	wr(h, EPDC_TCE_TIMING3,
	   FIELD_PREP(EPDC_TCE_TIMING3_GDOE_OFFSET_MASK, p->gdoe_offs) |
	   FIELD_PREP(EPDC_TCE_TIMING3_GDCLK_OFFSET_MASK, p->gdclk_offs));

	wr(h, EPDC_TCE_SDCFG, EPDC_TCE_SDCFG_SDCLK_HOLD | EPDC_TCE_SDCFG_SDSHR |
	   FIELD_PREP(EPDC_TCE_SDCFG_NUM_CE_MASK, num_ce) |
	   EPDC_TCE_SDCFG_SDDO_REFORMAT_FLIP_PIXELS |
	   FIELD_PREP(EPDC_TCE_SDCFG_PIXELS_PER_CE_MASK, p->xres / num_ce));
	wr(h, EPDC_TCE_GDCFG, EPDC_TCE_SDCFG_GDRL);	/* as the vendor writes it */
	wr(h, EPDC_TCE_POLARITY, EPDC_TCE_POLARITY_SDLE_POL_ACTIVE_HIGH |
	   EPDC_TCE_POLARITY_SDOE_POL_ACTIVE_HIGH | EPDC_TCE_POLARITY_GDOE_POL_ACTIVE_HIGH);

	wr(h, EPDC_IRQ_MASK, EPDC_IRQ_TCE_UNDERRUN_IRQ);
	wr(h, EPDC_GPIO, FIELD_PREP(EPDC_GPIO_PWRCTRL_MASK, 0) |
	   FIELD_PREP(EPDC_GPIO_BDR_MASK, 0));

	wr(h, EPDC_WVADDR, h->wave);
	wr(h, EPDC_WB_ADDR, h->wb);
	wr(h, EPDC_WB_ADDR_TCE, h->wb);
	return ret;
}
EXPORT_SYMBOL_IF_KUNIT(epdc_hw_init_settings);

/* spec section 4 (V epdc_powerup: CTRL_CLEAR = CLKGATE; epdc_powerdown: CTRL_SET = CLKGATE) */
void epdc_hw_gate(struct epdc_hw *h, bool closed)
{
	wr(h, closed ? EPDC_CTRL_SET : EPDC_CTRL_CLEAR, EPDC_CTRL_CLKGATE);
}
EXPORT_SYMBOL_IF_KUNIT(epdc_hw_gate);

/* spec sections 3 and 5 (V epdc_submit_update() in standard mode, draw_mode0) */
static void submit(struct epdc_hw *h, u32 lut, u32 mode, bool full, struct epdc_rect r,
		   u32 upd_fixed, u32 temp)
{
	u32 v;

	wr(h, EPDC_TEMP, temp);
	wr(h, EPDC_UPD_ADDR, 0);
	wr(h, EPDC_UPD_CORD, (r.y << EPDC_UPD_CORD_YCORD_OFFSET) | r.x);
	wr(h, EPDC_UPD_SIZE, (r.h << EPDC_UPD_SIZE_HEIGHT_OFFSET) | r.w);
	wr(h, EPDC_UPD_STRIDE, 0);
	wr(h, EPDC_UPD_FIXED, upd_fixed);
	v = EPDC_UPD_CTRL_USE_FIXED |		/* bit 31: V sets it always in standard mode */
	    FIELD_PREP(EPDC_UPD_CTRL_LUT_SEL_MASK, lut) |
	    FIELD_PREP(EPDC_UPD_CTRL_WAVEFORM_MODE_MASK, mode) |
	    (full ? EPDC_UPD_CTRL_UPDATE_MODE_FULL : 0);
	wr(h, lut < 32 ? EPDC_IRQ_MASK1_SET : EPDC_IRQ_MASK2_SET, BIT(lut % 32));
	wr(h, EPDC_IRQ_CLEAR, EPDC_IRQ_WB_CMPLT_IRQ | EPDC_IRQ_LUT_COL_IRQ);
	wr(h, EPDC_UPD_CTRL, v);
}

void epdc_hw_submit(struct epdc_hw *h, u32 lut, u32 mode, bool full, struct epdc_rect r, u32 temp)
{
	submit(h, lut, mode, full, r, 0, temp);
}
EXPORT_SYMBOL_IF_KUNIT(epdc_hw_submit);

void epdc_hw_submit_fixed(struct epdc_hw *h, u32 lut, u32 mode, struct epdc_rect r, u8 level,
			  u32 temp)
{
	u32 upd_fixed = FIELD_PREP(EPDC_UPD_FIXED_FIXNP_MASK, level) |
			EPDC_UPD_FIXED_FIXNP_EN |
			FIELD_PREP(EPDC_UPD_FIXED_FIXCP_MASK, level) |
			EPDC_UPD_FIXED_FIXCP_EN;

	submit(h, lut, mode, true, r, upd_fixed, temp);
}
EXPORT_SYMBOL_IF_KUNIT(epdc_hw_submit_fixed);

u64 epdc_hw_active(struct epdc_hw *h)
{
	return (u64)rd(h, EPDC_STATUS_LUTS) | (u64)rd(h, EPDC_STATUS_LUTS2) << 32 |
	       (u64)rd(h, EPDC_IRQ1) | (u64)rd(h, EPDC_IRQ2) << 32;
}
EXPORT_SYMBOL_IF_KUNIT(epdc_hw_active);

/*
 * The handover of a working buffer the CPU prepared (external16): WB_CMPLT, or WB_BUSY seen and
 * clear again, or the update's own LUT ended or running with WB_BUSY clear (observed on the device:
 * no WB event at times). WB_BUSY set never counts; another LUT proves nothing.
 */
static enum epdc_hw_handoff handed_over(bool complete, bool busy, u64 active, u64 done, u32 lut,
					bool *busy_seen)
{
	if (busy) {
		*busy_seen = true;
		return EPDC_HW_HANDOFFS;
	}
	if (complete)
		return EPDC_HW_WB_COMPLETE;
	if (*busy_seen)
		return EPDC_HW_WB_BUSY_ENDED;
	if (done & BIT_ULL(lut))
		return EPDC_HW_LUT_ENDED;
	if (active & BIT_ULL(lut))
		return EPDC_HW_LUT_STARTED;
	return EPDC_HW_HANDOFFS;
}

enum epdc_hw_handoff epdc_hw_handoff(struct epdc_hw *h, u32 lut, const atomic64_t *done)
{
	ktime_t t0 = ktime_get(), end = ktime_add_us(t0, 200000);
	enum epdc_hw_handoff how;
	u32 us;
	bool busy_seen = false;

	for (;;) {
		u64 active = (u64)rd(h, EPDC_STATUS_LUTS) | (u64)rd(h, EPDC_STATUS_LUTS2) << 32;
		u64 ended = (done ? (u64)atomic64_read(done) : 0) |
			    (u64)rd(h, EPDC_IRQ1) | (u64)rd(h, EPDC_IRQ2) << 32;

		how = handed_over(rd(h, EPDC_IRQ) & EPDC_IRQ_WB_CMPLT_IRQ,
				  rd(h, EPDC_STATUS) & EPDC_STATUS_WB_BUSY, active, ended, lut,
				  &busy_seen);
		if (how != EPDC_HW_HANDOFFS)
			break;
		if (ktime_after(ktime_get(), end)) {
			how = EPDC_HW_TIMED_OUT;
			break;
		}
		usleep_range(20, 40);
	}
	wr(h, EPDC_IRQ_CLEAR, EPDC_IRQ_WB_CMPLT_IRQ | EPDC_IRQ_LUT_COL_IRQ);
	h->handoffs[how]++;
	us = ktime_us_delta(ktime_get(), t0);
	h->handoff_max_us = max(h->handoff_max_us, us);
	return how;
}
EXPORT_SYMBOL_IF_KUNIT(epdc_hw_handoff);

int epdc_hw_wait_lut(struct epdc_hw *h, u32 lut, unsigned long timeout_us)
{
	u32 reg = lut < 32 ? EPDC_STATUS_LUTS : EPDC_STATUS_LUTS2, v;

	return readl_poll_timeout(h->regs + reg, v, !(v & BIT(lut % 32)), 20000, timeout_us);
}
EXPORT_SYMBOL_IF_KUNIT(epdc_hw_wait_lut);

u64 epdc_hw_ack(struct epdc_hw *h, bool *underrun)
{
	u32 l1 = rd(h, EPDC_IRQ1) & rd(h, EPDC_IRQ_MASK1);
	u32 l2 = rd(h, EPDC_IRQ2) & rd(h, EPDC_IRQ_MASK2);

	*underrun = rd(h, EPDC_IRQ) & EPDC_IRQ_TCE_UNDERRUN_IRQ;
	if (*underrun)
		wr(h, EPDC_IRQ_CLEAR, EPDC_IRQ_TCE_UNDERRUN_IRQ);
	if (l1) {
		wr(h, EPDC_IRQ_MASK1_CLEAR, l1);
		wr(h, EPDC_IRQ1_CLEAR, l1);
	}
	if (l2) {
		wr(h, EPDC_IRQ_MASK2_CLEAR, l2);
		wr(h, EPDC_IRQ2_CLEAR, l2);
	}
	return (u64)l1 | (u64)l2 << 32;
}
EXPORT_SYMBOL_IF_KUNIT(epdc_hw_ack);
