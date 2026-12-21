// SPDX-License-Identifier: GPL-2.0
/*
 * Copyright (C) 2026 Kuersat Akmaz
 *
 * KUnit tests of epdc_hw: register writes against the vendor driver's reference dump (column R of
 * docs/hardware.md section 2), on a register block in memory.
 */
#include <kunit/test.h>

#include "../epdc_hw.h"
#include "../epdc_regs.h"
#include "../epdc_wave.h"

#define REG_BLOCK_SIZE	0x800
#define WAVE_PHYS	0x9fe00000
#define WB_PHYS		0x9c000000

struct hw_rig {
	struct epdc_hw hw;
	u32 *mem;
};

static struct hw_rig *new_hw_rig(struct kunit *test, u32 sddo_width, bool has_pts)
{
	struct hw_rig *r = kunit_kzalloc(test, sizeof(*r), GFP_KERNEL);

	KUNIT_ASSERT_NOT_NULL(test, r);
	r->mem = kunit_kzalloc(test, REG_BLOCK_SIZE, GFP_KERNEL);
	KUNIT_ASSERT_NOT_NULL(test, r->mem);
	r->hw.regs = (void __iomem *)r->mem;
	r->hw.panel = epdc_hw_panel("eink,ed070kh3");
	KUNIT_ASSERT_NOT_NULL(test, r->hw.panel);
	r->hw.sddo_width = sddo_width;
	r->hw.pts = has_pts;
	r->hw.wave = WAVE_PHYS;
	r->hw.wb = WB_PHYS;
	return r;
}

static struct hw_rig *new_libra2_hw(struct kunit *test)
{
	return new_hw_rig(test, 16, true);
}

static u32 read_reg(const struct hw_rig *r, u32 offset)
{
	return r->mem[offset / 4];
}

static void write_reg(struct hw_rig *r, u32 offset, u32 value)
{
	r->mem[offset / 4] = value;
}

static void expect_reg(struct kunit *test, const struct hw_rig *r, u32 offset, u32 expected)
{
	u32 actual = read_reg(r, offset);

	KUNIT_EXPECT_EQ_MSG(test, actual, expected,
			    "reg 0x%03x: expected 0x%08x, got 0x%08x", offset, expected, actual);
}

static void known_panel_returns_libra2_timing_and_unknown_returns_null(struct kunit *test)
{
	const struct epdc_hw_panel *ed070kh3 = epdc_hw_panel("eink,ed070kh3");

	KUNIT_ASSERT_NOT_NULL(test, ed070kh3);
	KUNIT_EXPECT_STREQ(test, ed070kh3->name, "20210422_ED070KH3");
	KUNIT_EXPECT_EQ(test, ed070kh3->xres, 1680);
	KUNIT_EXPECT_EQ(test, ed070kh3->yres, 1264);
	KUNIT_EXPECT_EQ(test, ed070kh3->pixclock, 120000000);
	KUNIT_EXPECT_EQ(test, ed070kh3->hz, 85);

	KUNIT_EXPECT_NULL(test, epdc_hw_panel("eink,ed060xyz"));
	KUNIT_EXPECT_NULL(test, epdc_hw_panel("20210422_ED070KH3"));
	KUNIT_EXPECT_NULL(test, epdc_hw_panel(NULL));
}

/* spec section 2: every register matches the vendor driver's reference dump R */
static void init_settings_programs_16bit_pts_registers_matching_vendor_dump(struct kunit *test)
{
	struct hw_rig *r = new_libra2_hw(test);
	const u32 temp_range = 8;

	write_reg(r, EPDC_VERSION, 0x03000000);

	epdc_hw_init_settings(&r->hw, temp_range);

	KUNIT_EXPECT_EQ(test, r->hw.version, 0x03000000);
	KUNIT_EXPECT_EQ(test, read_reg(r, EPDC_CTRL_SET) & 0xf0, 0x40);
	expect_reg(test, r, EPDC_FORMAT, 0x00002400);
	expect_reg(test, r, EPDC_WB_FIELD3, 0x0000e881);
	expect_reg(test, r, EPDC_FIFOCTRL, 0x8000fffe);
	expect_reg(test, r, EPDC_TEMP, temp_range);
	expect_reg(test, r, EPDC_RES, 0x04f00690);
	expect_reg(test, r, EPDC_TCE_CTRL, 0x00040007);
	expect_reg(test, r, EPDC_TCE_HSCAN1, 0x00240024);
	expect_reg(test, r, EPDC_TCE_HSCAN2, 0x00c80018);
	expect_reg(test, r, EPDC_TCE_VSCAN, 0x000e0401);
	expect_reg(test, r, EPDC_TCE_OE, 0x0a140a14);
	expect_reg(test, r, EPDC_TCE_TIMING1, 0);
	expect_reg(test, r, EPDC_TCE_TIMING2, 0x03900263);
	expect_reg(test, r, EPDC_TCE_TIMING3, 0x0000003b);
	expect_reg(test, r, EPDC_TCE_SDCFG, 0x00314690);
	expect_reg(test, r, EPDC_TCE_GDCFG, 0x00000010);
	expect_reg(test, r, EPDC_TCE_POLARITY, 0x0000000e);
	expect_reg(test, r, EPDC_IRQ_MASK, 0x00040000);
	expect_reg(test, r, EPDC_GPIO, 0);
	expect_reg(test, r, EPDC_WVADDR, WAVE_PHYS);
	expect_reg(test, r, EPDC_WB_ADDR, WB_PHYS);
	expect_reg(test, r, EPDC_WB_ADDR_TCE, WB_PHYS);
}

static void init_settings_configures_8bit_bus_and_clears_pts_when_absent(struct kunit *test)
{
	struct hw_rig *r = new_hw_rig(test, 8, false);

	epdc_hw_init_settings(&r->hw, 3);

	expect_reg(test, r, EPDC_TCE_CTRL, 0x00040002);
	expect_reg(test, r, EPDC_WB_FIELD3, 0);
}

static void submit_full_update_writes_geometry_control_and_low_lut_irq_mask(struct kunit *test)
{
	struct hw_rig *r = new_libra2_hw(test);
	struct epdc_rect area = { 10, 20, 30, 40 };

	write_reg(r, EPDC_UPD_FIXED, 0x1234);

	epdc_hw_submit(&r->hw, 3, EPDC_WAVE_GC16, true, area, 7);

	expect_reg(test, r, EPDC_TEMP, 7);
	expect_reg(test, r, EPDC_UPD_ADDR, 0);
	expect_reg(test, r, EPDC_UPD_CORD, (20 << 16) | 10);
	expect_reg(test, r, EPDC_UPD_SIZE, (40 << 16) | 30);
	expect_reg(test, r, EPDC_UPD_STRIDE, 0);
	expect_reg(test, r, EPDC_UPD_FIXED, 0);
	expect_reg(test, r, EPDC_UPD_CTRL, 0x80030201);
	expect_reg(test, r, EPDC_IRQ_MASK1_SET, BIT(3));
	expect_reg(test, r, EPDC_IRQ_CLEAR, EPDC_IRQ_WB_CMPLT_IRQ | EPDC_IRQ_LUT_COL_IRQ);
}

static void submit_partial_update_on_high_lut_enables_irq_mask2(struct kunit *test)
{
	struct hw_rig *r = new_libra2_hw(test);
	struct epdc_rect area = { 1, 2, 3, 4 };
	const u32 lut_40 = 40;

	epdc_hw_submit(&r->hw, lut_40, EPDC_WAVE_GL16, false, area, 5);

	expect_reg(test, r, EPDC_UPD_CTRL, 0x80280300);
	expect_reg(test, r, EPDC_IRQ_MASK2_SET, BIT(8));
}

static void submit_fixed_init_update_programs_fixed_white_levels_on_lut0(struct kunit *test)
{
	struct hw_rig *r = new_libra2_hw(test);
	struct epdc_rect whole_panel = { 0, 0, 1680, 1264 };

	epdc_hw_submit_fixed(&r->hw, 0, EPDC_WAVE_INIT, whole_panel, 0xff, 5);

	expect_reg(test, r, EPDC_UPD_FIXED, 0xc000ffff);
	expect_reg(test, r, EPDC_UPD_CTRL, 0x80000001);
	expect_reg(test, r, EPDC_UPD_SIZE, (1264 << 16) | 1680);
}

static void clock_gate_sets_or_clears_clkgate_bit(struct kunit *test)
{
	struct hw_rig *r = new_libra2_hw(test);

	epdc_hw_gate(&r->hw, true);
	expect_reg(test, r, EPDC_CTRL_SET, EPDC_CTRL_CLKGATE);

	epdc_hw_gate(&r->hw, false);
	expect_reg(test, r, EPDC_CTRL_CLEAR, EPDC_CTRL_CLKGATE);
}

static void ack_returns_enabled_ended_luts_and_clears_masks_and_underrun(struct kunit *test)
{
	struct hw_rig *r = new_libra2_hw(test);
	bool underrun = false;
	u64 ended;

	write_reg(r, EPDC_IRQ1, BIT(3) | BIT(4));
	write_reg(r, EPDC_IRQ_MASK1, BIT(3));
	write_reg(r, EPDC_IRQ2, BIT(1));
	write_reg(r, EPDC_IRQ_MASK2, BIT(1));
	write_reg(r, EPDC_IRQ, EPDC_IRQ_TCE_UNDERRUN_IRQ);

	ended = epdc_hw_ack(&r->hw, &underrun);

	KUNIT_EXPECT_EQ(test, ended, BIT_ULL(3) | BIT_ULL(33));
	KUNIT_EXPECT_TRUE(test, underrun);
	expect_reg(test, r, EPDC_IRQ_MASK1_CLEAR, BIT(3));
	expect_reg(test, r, EPDC_IRQ1_CLEAR, BIT(3));
	expect_reg(test, r, EPDC_IRQ_MASK2_CLEAR, BIT(1));
	expect_reg(test, r, EPDC_IRQ2_CLEAR, BIT(1));
	expect_reg(test, r, EPDC_IRQ_CLEAR, EPDC_IRQ_TCE_UNDERRUN_IRQ);
}

static void ack_returns_zero_and_clears_underrun_flag_when_idle(struct kunit *test)
{
	struct hw_rig *r = new_libra2_hw(test);
	bool underrun = true;
	u64 ended;

	ended = epdc_hw_ack(&r->hw, &underrun);

	KUNIT_EXPECT_EQ(test, ended, 0);
	KUNIT_EXPECT_FALSE(test, underrun);
}

static void active_unions_running_luts_and_unacknowledged_irqs(struct kunit *test)
{
	struct hw_rig *r = new_libra2_hw(test);
	u64 active;

	write_reg(r, EPDC_STATUS_LUTS, BIT(2));
	write_reg(r, EPDC_STATUS_LUTS2, BIT(0));
	write_reg(r, EPDC_IRQ1, BIT(5));
	write_reg(r, EPDC_IRQ2, BIT(4));

	active = epdc_hw_active(&r->hw);

	KUNIT_EXPECT_EQ(test, active, BIT_ULL(2) | BIT_ULL(32) | BIT_ULL(5) | BIT_ULL(36));
}

static void handoff_succeeds_on_wb_complete_and_clears_irq_bits(struct kunit *test)
{
	struct hw_rig *r = new_libra2_hw(test);
	enum epdc_hw_handoff how;

	write_reg(r, EPDC_IRQ, EPDC_IRQ_WB_CMPLT_IRQ);

	how = epdc_hw_handoff(&r->hw, 3, NULL);

	KUNIT_EXPECT_EQ(test, how, EPDC_HW_WB_COMPLETE);
	expect_reg(test, r, EPDC_IRQ_CLEAR, EPDC_IRQ_WB_CMPLT_IRQ | EPDC_IRQ_LUT_COL_IRQ);
}

static void handoff_succeeds_when_own_lut_started_or_already_ended(struct kunit *test)
{
	struct hw_rig *started_rig = new_libra2_hw(test);
	struct hw_rig *ended_rig = new_libra2_hw(test);
	atomic64_t ended = ATOMIC64_INIT(BIT_ULL(3));

	write_reg(started_rig, EPDC_STATUS_LUTS, BIT(3));

	KUNIT_EXPECT_EQ(test, epdc_hw_handoff(&started_rig->hw, 3, NULL), EPDC_HW_LUT_STARTED);
	KUNIT_EXPECT_EQ(test, epdc_hw_handoff(&ended_rig->hw, 3, &ended), EPDC_HW_LUT_ENDED);
}

static void handoff_times_out_when_only_another_lut_runs_or_wb_stays_busy(struct kunit *test)
{
	struct hw_rig *other_lut_rig = new_libra2_hw(test);
	struct hw_rig *busy_wb_rig = new_libra2_hw(test);

	write_reg(other_lut_rig, EPDC_STATUS_LUTS, BIT(4));
	write_reg(busy_wb_rig, EPDC_STATUS, EPDC_STATUS_WB_BUSY);
	write_reg(busy_wb_rig, EPDC_IRQ, EPDC_IRQ_WB_CMPLT_IRQ);

	KUNIT_EXPECT_EQ(test, epdc_hw_handoff(&other_lut_rig->hw, 3, NULL), EPDC_HW_TIMED_OUT);
	KUNIT_EXPECT_EQ(test, other_lut_rig->hw.handoffs[EPDC_HW_TIMED_OUT], 1);
	KUNIT_EXPECT_EQ(test, epdc_hw_handoff(&busy_wb_rig->hw, 3, NULL), EPDC_HW_TIMED_OUT);
}

static void wait_lut_returns_immediately_when_idle_and_times_out_while_running(struct kunit *test)
{
	struct hw_rig *r = new_libra2_hw(test);

	write_reg(r, EPDC_STATUS_LUTS, BIT(1));
	KUNIT_EXPECT_EQ(test, epdc_hw_wait_lut(&r->hw, 0, 1000), 0);

	write_reg(r, EPDC_STATUS_LUTS, BIT(0));
	KUNIT_EXPECT_EQ(test, epdc_hw_wait_lut(&r->hw, 0, 30000), -ETIMEDOUT);
}

static struct kunit_case epdc_hw_test_cases[] = {
	KUNIT_CASE(known_panel_returns_libra2_timing_and_unknown_returns_null),
	KUNIT_CASE(init_settings_programs_16bit_pts_registers_matching_vendor_dump),
	KUNIT_CASE(init_settings_configures_8bit_bus_and_clears_pts_when_absent),
	KUNIT_CASE(submit_full_update_writes_geometry_control_and_low_lut_irq_mask),
	KUNIT_CASE(submit_partial_update_on_high_lut_enables_irq_mask2),
	KUNIT_CASE(submit_fixed_init_update_programs_fixed_white_levels_on_lut0),
	KUNIT_CASE(clock_gate_sets_or_clears_clkgate_bit),
	KUNIT_CASE(ack_returns_enabled_ended_luts_and_clears_masks_and_underrun),
	KUNIT_CASE(ack_returns_zero_and_clears_underrun_flag_when_idle),
	KUNIT_CASE(active_unions_running_luts_and_unacknowledged_irqs),
	KUNIT_CASE(handoff_succeeds_on_wb_complete_and_clears_irq_bits),
	KUNIT_CASE(handoff_succeeds_when_own_lut_started_or_already_ended),
	KUNIT_CASE(handoff_times_out_when_only_another_lut_runs_or_wb_stays_busy),
	KUNIT_CASE(wait_lut_returns_immediately_when_idle_and_times_out_while_running),
	{}
};

static struct kunit_suite epdc_hw_test_suite = {
	.name = "libra-epdc-hw",
	.test_cases = epdc_hw_test_cases,
};

kunit_test_suite(epdc_hw_test_suite);

MODULE_DESCRIPTION("KUnit tests of the libra-epdc hardware layer (registers)");
MODULE_LICENSE("GPL");
MODULE_IMPORT_NS("EXPORTED_FOR_KUNIT_TESTING");
