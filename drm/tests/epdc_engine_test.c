// SPDX-License-Identifier: GPL-2.0
/*
 * Copyright (C) 2026 Kuersat Akmaz
 *
 * KUnit tests of epdc_engine: images to hardware updates against a recording fake hardware.
 */
#include <kunit/test.h>
#include <linux/bits.h>
#include <linux/errno.h>
#include <linux/string.h>

#include "../epdc_dwell.h"
#include "../epdc_engine.h"

#define PANEL_W		64
#define PANEL_H		64

struct submitted_update {
	u32 lut;
	u32 mode;
	bool full;
	struct epdc_rect rect;
	int temp_range;
};

struct fake_hw {
	int power_err;
	int temp_celsius;
	int temp_err;
	bool drop_to_5c_on_power_on;
	u32 power_ons, idles, wakes;
	u16 *shadow;
	u32 lut_words_at_wake;
	u32 lut_words_at_power_on;
	u32 count;
	struct submitted_update updates[EPDC_LUTS];
};

struct engine_rig {
	struct epdc_engine e;
	struct fake_hw hw;
	u16 *wb, *shadow;
};

/* three ranges: < 10 C -> 0, 10..29 C -> 1, >= 30 C -> 2 */
static const struct epdc_wave_info three_range_wave = {
	.nt = 3,
	.bounds = { 0, 10, 30 },
};

static struct epdc_rect rect(u32 x, u32 y, u32 w, u32 h)
{
	return (struct epdc_rect){ x, y, w, h };
}

static u32 count_active_lut_words(const struct fake_hw *f)
{
	u32 i, n = 0;

	for (i = 0; f->shadow && i < PANEL_W * PANEL_H; i++)
		n += EPDC_WB_LUT(f->shadow[i]) != 0;
	return n;
}

static void fake_wake(void *hw)
{
	struct fake_hw *f = hw;

	f->wakes++;
	f->lut_words_at_wake = count_active_lut_words(f);
}

static int fake_power_on(void *hw)
{
	struct fake_hw *f = hw;

	f->lut_words_at_power_on = count_active_lut_words(f);
	if (f->power_err)
		return f->power_err;
	f->power_ons++;
	if (f->drop_to_5c_on_power_on)
		f->temp_celsius = 5;
	return 0;
}

static void fake_idle(void *hw)
{
	((struct fake_hw *)hw)->idles++;
}

static int fake_temperature(void *hw, int *celsius)
{
	struct fake_hw *f = hw;

	*celsius = f->temp_celsius;
	return f->temp_err;
}

static void fake_submit(void *hw, u32 lut, u32 mode, bool full, struct epdc_rect r, int temp_range)
{
	struct fake_hw *f = hw;

	if (f->count < EPDC_LUTS)
		f->updates[f->count] = (struct submitted_update){
			.lut = lut, .mode = mode, .full = full, .rect = r,
			.temp_range = temp_range,
		};
	f->count++;
}

static const struct epdc_engine_hw fake_hw_ops = {
	.wake = fake_wake,
	.power_on = fake_power_on,
	.idle = fake_idle,
	.temperature = fake_temperature,
	.submit = fake_submit,
};

static void fini_engine(void *e)
{
	epdc_engine_fini(e);
}

static struct engine_rig *new_engine_with(struct kunit *test, u32 w, u32 h,
					  const struct epdc_dwell *dwell)
{
	struct engine_rig *r = kunit_kzalloc(test, sizeof(*r), GFP_KERNEL);
	int ret;

	KUNIT_ASSERT_NOT_NULL(test, r);
	r->wb = kunit_kcalloc(test, w * h, sizeof(u16), GFP_KERNEL);
	r->shadow = kunit_kcalloc(test, w * h, sizeof(u16), GFP_KERNEL);
	KUNIT_ASSERT_NOT_NULL(test, r->wb);
	KUNIT_ASSERT_NOT_NULL(test, r->shadow);
	r->hw.temp_celsius = 25;
	r->hw.shadow = w == PANEL_W && h == PANEL_H ? r->shadow : NULL;
	ret = epdc_engine_init(&r->e, w, h, r->wb, r->shadow, &three_range_wave, 25, dwell,
			       &fake_hw_ops, &r->hw);
	KUNIT_ASSERT_EQ(test, ret, 0);
	KUNIT_ASSERT_EQ(test, kunit_add_action_or_reset(test, fini_engine, &r->e), 0);
	return r;
}

static struct engine_rig *new_engine(struct kunit *test)
{
	return new_engine_with(test, PANEL_W, PANEL_H, &epdc_dwell_ed070kh3);
}

static void paint(struct engine_rig *r, struct epdc_rect area, u8 gray)
{
	u32 y;

	for (y = area.y; y < area.y + area.h; y++)
		memset(r->e.next + y * r->e.w + area.x, gray, area.w);
}

static void show_area(struct engine_rig *r, struct epdc_rect damage)
{
	struct epdc_show s = {
		.damage = &damage,
		.ndamage = epdc_rect_empty(damage) ? 0 : 1,
	};

	epdc_engine_show(&r->e, &s);
}

static void show_with_photo(struct engine_rig *r, struct epdc_rect damage, struct epdc_rect photo)
{
	struct epdc_show s = {
		.damage = &damage, .ndamage = 1,
		.photos = &photo, .nphotos = 1,
	};

	epdc_engine_show(&r->e, &s);
}

static void show_to_stay(struct engine_rig *r, struct epdc_rect damage)
{
	struct epdc_show s = {
		.damage = &damage,
		.ndamage = epdc_rect_empty(damage) ? 0 : 1,
		.stay = true,
	};

	epdc_engine_show(&r->e, &s);
}

static void draw_and_run_at(struct engine_rig *r, struct epdc_rect area, u8 gray, u32 seconds)
{
	epdc_engine_clock(&r->e, seconds);
	paint(r, area, gray);
	show_area(r, area);
	epdc_engine_run(&r->e);
}

static void complete_lut(struct engine_rig *r, u32 lut)
{
	epdc_engine_done(&r->e, BIT_ULL(lut));
	epdc_engine_run(&r->e);
}

static u32 finish_all_updates(struct engine_rig *r)
{
	u32 rounds = 0;

	while (r->e.sched.luts) {
		epdc_engine_done(&r->e, r->e.sched.luts);
		epdc_engine_run(&r->e);
		rounds++;
	}
	return rounds;
}

static void expect_rect(struct kunit *test, struct epdc_rect actual, struct epdc_rect expected)
{
	KUNIT_EXPECT_EQ_MSG(test, actual.x, expected.x,
			    "expected rect (%u,%u %ux%u), got (%u,%u %ux%u)",
			    expected.x, expected.y, expected.w, expected.h,
			    actual.x, actual.y, actual.w, actual.h);
	KUNIT_EXPECT_EQ(test, actual.y, expected.y);
	KUNIT_EXPECT_EQ(test, actual.w, expected.w);
	KUNIT_EXPECT_EQ(test, actual.h, expected.h);
}

static void expect_wb_level(struct kunit *test, const struct engine_rig *r, struct epdc_rect area,
			    u32 expected_level, int expected_lut)
{
	u32 x, y, mismatches = 0;

	for (y = area.y; y < area.y + area.h; y++)
		for (x = area.x; x < area.x + area.w; x++) {
			u16 word = r->shadow[y * r->e.w + x];

			mismatches += EPDC_WB_NP(word) != expected_level ||
				      (expected_lut >= 0 && EPDC_WB_LUT(word) != expected_lut) ||
				      r->wb[y * r->e.w + x] != word;
		}
	KUNIT_EXPECT_EQ_MSG(test, mismatches, 0,
			    "wb area (%u,%u %ux%u): expected level %u lut %d",
			    area.x, area.y, area.w, area.h, expected_level, expected_lut);
}

static void expect_wb_settled(struct kunit *test, const struct engine_rig *r, struct epdc_rect area,
			      u32 expected_level)
{
	expect_wb_level(test, r, area, expected_level, 0);
}

static void expect_halo_pixel(struct kunit *test, const struct engine_rig *r, u32 x, u32 y,
			      u32 lut)
{
	u16 expected = (u16)(lut << 10 | EPDC_WB_PTS_CLEAN | epdc_wb_idle(15));

	KUNIT_EXPECT_EQ(test, r->shadow[y * r->e.w + x], expected);
}

static void expect_submission(struct kunit *test, const struct engine_rig *r, u32 index, u32 mode,
			      bool full, struct epdc_rect expected_rect)
{
	KUNIT_ASSERT_GT(test, r->hw.count, index);
	KUNIT_EXPECT_EQ(test, r->hw.updates[index].mode, mode);
	KUNIT_EXPECT_EQ(test, r->hw.updates[index].full, full);
	expect_rect(test, r->hw.updates[index].rect, expected_rect);
}

static void initial_panel_is_idle_white_and_touches_no_hardware(struct kunit *test)
{
	struct engine_rig *r = new_engine(test);
	u32 i;

	for (i = 0; i < PANEL_W * PANEL_H; i++) {
		KUNIT_ASSERT_EQ(test, r->e.next[i], 0xff);
		KUNIT_ASSERT_EQ(test, r->e.target[i], 0xff);
		KUNIT_ASSERT_EQ(test, r->shadow[i], EPDC_WB_WHITE);
	}
	KUNIT_EXPECT_TRUE(test, epdc_engine_idle(&r->e));
	KUNIT_EXPECT_EQ(test, r->hw.power_ons + r->hw.count, 0);
}

static void show_only_records_damage_while_run_wakes_merges_submits_and_settles(struct kunit *test)
{
	struct engine_rig *r = new_engine(test);
	struct epdc_rect box = rect(16, 16, 8, 8);
	struct epdc_rect box_with_halo = rect(15, 15, 10, 10);

	paint(r, box, 0x00);
	show_area(r, box);

	KUNIT_EXPECT_EQ(test, r->hw.power_ons + r->hw.count, 0);
	KUNIT_EXPECT_FALSE(test, epdc_engine_idle(&r->e));
	KUNIT_EXPECT_EQ(test, r->e.n.images, 1);

	epdc_engine_run(&r->e);

	KUNIT_EXPECT_EQ(test, r->hw.power_ons, 1);
	KUNIT_EXPECT_EQ(test, r->hw.wakes, 1);
	KUNIT_EXPECT_EQ(test, r->hw.lut_words_at_wake, 0);
	KUNIT_EXPECT_GE(test, r->hw.lut_words_at_power_on, 64);
	KUNIT_ASSERT_EQ(test, r->hw.count, 1);
	expect_submission(test, r, 0, EPDC_WAVE_GL16, false, box_with_halo);
	KUNIT_EXPECT_EQ(test, r->hw.updates[0].lut, 1);
	KUNIT_EXPECT_EQ(test, r->hw.updates[0].temp_range, 1);
	expect_wb_level(test, r, box, 0, 1);
	expect_halo_pixel(test, r, 15, 16, 1);
	KUNIT_EXPECT_EQ(test, r->e.n.updates, 1);
	KUNIT_EXPECT_EQ(test, r->e.n.planned, 1);
	KUNIT_EXPECT_FALSE(test, epdc_engine_idle(&r->e));
	KUNIT_EXPECT_EQ(test, r->hw.idles, 0);

	complete_lut(r, 1);

	expect_wb_settled(test, r, box, 0);
	KUNIT_EXPECT_EQ(test, EPDC_WB_CP(r->shadow[16 * PANEL_W + 16]), 0);
	KUNIT_EXPECT_EQ(test, r->shadow[16 * PANEL_W + 15], epdc_wb_idle(15));
	KUNIT_EXPECT_TRUE(test, epdc_engine_idle(&r->e));
	KUNIT_EXPECT_EQ(test, r->hw.idles, 1);
	KUNIT_EXPECT_EQ(test, r->e.target[16 * PANEL_W + 16], 0);
}

static void sub_level_change_wakes_and_submits_nothing(struct kunit *test)
{
	struct engine_rig *r = new_engine(test);
	struct epdc_rect box = rect(16, 16, 8, 8);

	/* 0xff and 0xf0 share panel level 15 */
	paint(r, box, 0xf0);
	show_area(r, box);
	epdc_engine_run(&r->e);

	KUNIT_EXPECT_EQ(test, r->hw.power_ons + r->hw.wakes + r->hw.count, 0);
	KUNIT_EXPECT_TRUE(test, epdc_engine_idle(&r->e));
}

static void waiting_update_keeps_own_levels_before_later_image_is_planned(struct kunit *test)
{
	struct engine_rig *r = new_engine(test);
	struct epdc_rect box = rect(16, 16, 8, 8);

	paint(r, box, 0x00);
	show_area(r, box);
	epdc_engine_run(&r->e);

	paint(r, box, 0x80);
	show_area(r, box);
	epdc_engine_run(&r->e);
	KUNIT_EXPECT_EQ(test, r->hw.count, 1);

	paint(r, box, 0x40);
	show_area(r, box);
	epdc_engine_run(&r->e);
	KUNIT_EXPECT_EQ(test, r->hw.count, 1);

	complete_lut(r, r->hw.updates[0].lut);
	KUNIT_ASSERT_EQ(test, r->hw.count, 2);
	expect_wb_level(test, r, box, 8, r->hw.updates[1].lut);

	epdc_engine_run(&r->e);
	KUNIT_EXPECT_EQ(test, r->hw.count, 2);

	complete_lut(r, r->hw.updates[1].lut);
	KUNIT_ASSERT_EQ(test, r->hw.count, 3);
	expect_wb_level(test, r, box, 4, r->hw.updates[2].lut);

	complete_lut(r, r->hw.updates[2].lut);
	KUNIT_EXPECT_TRUE(test, epdc_engine_idle(&r->e));
	KUNIT_EXPECT_EQ(test, r->e.n.images, 3);
}

static void rapid_commits_skip_intermediate_images_and_show_final_state(struct kunit *test)
{
	struct engine_rig *r = new_engine(test);
	struct epdc_rect first = rect(16, 16, 8, 8);
	struct epdc_rect second = rect(40, 40, 8, 8);

	paint(r, first, 0x00);
	show_area(r, first);
	paint(r, first, 0x80);
	paint(r, second, 0x00);
	show_area(r, second);
	show_area(r, first);

	epdc_engine_run(&r->e);

	expect_wb_level(test, r, first, 8, -1);
	expect_wb_level(test, r, second, 0, -1);
	KUNIT_EXPECT_EQ(test, r->e.n.images, 3);
}

static void stay_cleans_whole_panel_even_without_damage(struct kunit *test)
{
	struct engine_rig *r = new_engine(test);
	struct epdc_rect whole = rect(0, 0, PANEL_W, PANEL_H);

	show_to_stay(r, rect(0, 0, 0, 0));
	KUNIT_EXPECT_FALSE(test, epdc_engine_idle(&r->e));

	epdc_engine_run(&r->e);

	KUNIT_ASSERT_EQ(test, r->hw.count, 1);
	expect_submission(test, r, 0, EPDC_WAVE_GC16, true, whole);
	expect_wb_level(test, r, whole, 15, r->hw.updates[0].lut);
	KUNIT_EXPECT_EQ(test, r->e.n.cleanings, 1);
}

static void stay_waits_for_earlier_updates_then_cleans_resulting_image(struct kunit *test)
{
	struct engine_rig *r = new_engine(test);
	struct epdc_rect box = rect(16, 16, 8, 8);
	struct epdc_rect whole = rect(0, 0, PANEL_W, PANEL_H);

	paint(r, box, 0x00);
	show_area(r, box);
	epdc_engine_run(&r->e);

	paint(r, box, 0x80);
	show_area(r, box);
	epdc_engine_run(&r->e);

	show_to_stay(r, rect(0, 0, 0, 0));
	epdc_engine_run(&r->e);
	KUNIT_EXPECT_EQ(test, r->hw.count, 1);

	complete_lut(r, r->hw.updates[0].lut);
	complete_lut(r, r->hw.updates[1].lut);

	KUNIT_ASSERT_EQ(test, r->hw.count, 3);
	expect_submission(test, r, 2, EPDC_WAVE_GC16, true, whole);
	expect_wb_level(test, r, box, 8, r->hw.updates[2].lut);
}

/* S22/S19: a normal image replacing an unplanned stay image does not flash the whole panel */
static void image_replacing_unplanned_stay_does_not_clean_whole_panel(struct kunit *test)
{
	struct engine_rig *r = new_engine(test);
	struct epdc_rect box = rect(16, 16, 8, 8);
	struct epdc_rect whole = rect(0, 0, PANEL_W, PANEL_H);

	paint(r, box, 0x00);
	show_area(r, box);
	epdc_engine_run(&r->e);

	memset(r->e.next, 0xff, PANEL_W * PANEL_H);
	show_to_stay(r, whole);
	paint(r, box, 0x80);
	show_area(r, whole);

	complete_lut(r, r->hw.updates[0].lut);

	KUNIT_ASSERT_EQ(test, r->hw.count, 2);
	KUNIT_EXPECT_FALSE(test, r->hw.updates[1].full);
	KUNIT_EXPECT_EQ(test, r->e.n.cleanings, 0);
	expect_wb_level(test, r, box, 8, -1);
}

static void appearing_photo_cleans_and_disappearing_photo_is_ordinary(struct kunit *test)
{
	struct engine_rig *r = new_engine(test);
	struct epdc_rect photo = rect(8, 8, 24, 24);
	struct epdc_rect photo_with_halo = rect(7, 7, 26, 26);

	paint(r, photo, 0xc0);
	show_with_photo(r, photo, photo);
	epdc_engine_run(&r->e);

	KUNIT_ASSERT_EQ(test, r->hw.count, 1);
	expect_submission(test, r, 0, EPDC_WAVE_GC16, true, photo);
	epdc_engine_done(&r->e, BIT_ULL(r->hw.updates[0].lut));

	paint(r, photo, 0xff);
	show_area(r, photo);
	epdc_engine_run(&r->e);

	KUNIT_ASSERT_EQ(test, r->hw.count, 2);
	expect_submission(test, r, 1, EPDC_WAVE_GL16, false, photo_with_halo);
	KUNIT_EXPECT_EQ(test, r->e.n.cleanings, 1);
}

static void power_failure_reverts_pixels_requeues_job_and_retries_on_next_run(struct kunit *test)
{
	struct engine_rig *r = new_engine(test);
	struct epdc_rect box = rect(16, 16, 8, 8);

	r->hw.power_err = -EIO;
	paint(r, box, 0x00);
	show_area(r, box);

	epdc_engine_run(&r->e);

	KUNIT_EXPECT_EQ(test, r->hw.count, 0);
	KUNIT_EXPECT_EQ(test, r->e.n.power_failed, 1);
	KUNIT_EXPECT_FALSE(test, epdc_engine_idle(&r->e));
	KUNIT_EXPECT_EQ(test, r->hw.idles, 0);
	KUNIT_EXPECT_GE(test, r->hw.lut_words_at_power_on, 64);
	KUNIT_EXPECT_EQ(test, count_active_lut_words(&r->hw), 0);
	KUNIT_EXPECT_EQ(test, r->e.sched.luts, 0);
	KUNIT_EXPECT_EQ(test, r->e.sched.nwaiting, 1);

	r->hw.power_err = 0;
	epdc_engine_run(&r->e);

	KUNIT_ASSERT_EQ(test, r->hw.count, 1);
	expect_wb_level(test, r, box, 0, r->hw.updates[0].lut);
}

static void update_uses_temperature_reread_after_supply_turns_on(struct kunit *test)
{
	struct engine_rig *r = new_engine(test);
	struct epdc_rect box = rect(16, 16, 8, 8);

	/* remembered 25 C (range 1), but PMIC sensor reports 5 C (range 0) once powered */
	r->hw.drop_to_5c_on_power_on = true;
	paint(r, box, 0x00);
	show_area(r, box);

	epdc_engine_run(&r->e);

	KUNIT_ASSERT_EQ(test, r->hw.count, 1);
	KUNIT_EXPECT_EQ(test, r->hw.updates[0].temp_range, 0);
	KUNIT_EXPECT_EQ(test, r->e.celsius, 5);
}

static void engine_reports_stalled_only_when_work_waits_with_no_running_lut(struct kunit *test)
{
	struct engine_rig *r = new_engine(test);
	struct epdc_rect box = rect(16, 16, 8, 8);

	KUNIT_EXPECT_FALSE(test, epdc_engine_stalled(&r->e));

	r->hw.power_err = -EIO;
	paint(r, box, 0x00);
	show_area(r, box);
	epdc_engine_run(&r->e);
	KUNIT_EXPECT_TRUE(test, epdc_engine_stalled(&r->e));

	r->hw.power_err = 0;
	epdc_engine_run(&r->e);
	KUNIT_ASSERT_EQ(test, r->hw.count, 1);
	KUNIT_EXPECT_FALSE(test, epdc_engine_stalled(&r->e));

	complete_lut(r, r->hw.updates[0].lut);
	KUNIT_EXPECT_FALSE(test, epdc_engine_stalled(&r->e));
}

static void temperature_read_failure_keeps_last_range_and_increments_counter(struct kunit *test)
{
	struct engine_rig *r = new_engine(test);
	struct epdc_rect first = rect(16, 16, 8, 8);
	struct epdc_rect separate = rect(48, 48, 8, 8);

	r->hw.temp_celsius = 35;
	paint(r, first, 0x00);
	show_area(r, first);
	epdc_engine_run(&r->e);

	r->hw.temp_celsius = 5;
	r->hw.temp_err = -EIO;
	paint(r, separate, 0x00);
	show_area(r, separate);
	epdc_engine_run(&r->e);

	KUNIT_ASSERT_EQ(test, r->hw.count, 2);
	KUNIT_EXPECT_EQ(test, r->hw.updates[0].temp_range, 2);
	KUNIT_EXPECT_EQ(test, r->hw.updates[1].temp_range, 2);
	KUNIT_EXPECT_EQ(test, r->e.n.temp_failed, 1);
}

static void watchdog_settles_only_luts_no_longer_active_in_hardware(struct kunit *test)
{
	struct engine_rig *r = new_engine(test);
	struct epdc_rect box = rect(16, 16, 8, 8);
	u32 lut;

	paint(r, box, 0x00);
	show_area(r, box);
	epdc_engine_run(&r->e);
	lut = r->hw.updates[0].lut;

	epdc_engine_lost(&r->e, BIT_ULL(lut));
	KUNIT_EXPECT_EQ(test, r->e.n.lost, 0);
	expect_wb_level(test, r, box, 0, lut);

	epdc_engine_lost(&r->e, 0);
	epdc_engine_run(&r->e);

	KUNIT_EXPECT_EQ(test, r->e.n.lost, 1);
	expect_wb_settled(test, r, box, 0);
	KUNIT_EXPECT_TRUE(test, epdc_engine_idle(&r->e));
}

static void update_whose_wb_pixels_already_match_target_submits_nothing(struct kunit *test)
{
	struct engine_rig *r = new_engine(test);
	struct epdc_rect box = rect(16, 16, 8, 8);
	u32 x, y;

	for (y = box.y; y < box.y + box.h; y++)
		for (x = box.x; x < box.x + box.w; x++) {
			r->wb[y * PANEL_W + x] = epdc_wb_idle(0);
			r->shadow[y * PANEL_W + x] = epdc_wb_idle(0);
		}
	paint(r, box, 0x00);
	show_area(r, box);

	epdc_engine_run(&r->e);

	KUNIT_EXPECT_EQ(test, r->hw.power_ons, 0);
	KUNIT_EXPECT_EQ(test, r->hw.count, 0);
	KUNIT_EXPECT_EQ(test, r->e.n.unchanged, 1);
	KUNIT_EXPECT_TRUE(test, epdc_engine_idle(&r->e));
}

static void damage_overflow_and_out_of_bounds_rects_update_all_changes(struct kunit *test)
{
	struct engine_rig *r = new_engine(test);
	struct epdc_rect *rects = kunit_kcalloc(test, 80, sizeof(*rects), GFP_KERNEL);
	struct epdc_show show_many = { .damage = rects, .ndamage = 80 };
	u32 i;

	KUNIT_ASSERT_NOT_NULL(test, rects);
	for (i = 0; i < 79; i++) {
		rects[i] = rect(i % 10 * 6, i / 10 * 7, 1, 1);
		r->e.next[rects[i].y * PANEL_W + rects[i].x] = 0x00;
	}
	rects[79] = rect(60, 60, 100, 100);
	paint(r, rect(60, 60, 4, 4), 0x00);

	epdc_engine_show(&r->e, &show_many);
	epdc_engine_run(&r->e);

	for (i = 0; i < 79; i++)
		expect_wb_level(test, r, rects[i], 0, -1);
	expect_wb_level(test, r, rect(60, 60, 4, 4), 0, -1);
}

static void photo_and_text_submit_together_with_disjoint_pixel_ownership(struct kunit *test)
{
	struct engine_rig *r = new_engine(test);
	struct epdc_rect photo = rect(16, 16, 16, 16);
	struct epdc_rect far_text = rect(8, 8, 4, 4);
	struct epdc_rect beside_photo = rect(32, 20, 2, 2);
	struct epdc_rect whole = rect(0, 0, PANEL_W, PANEL_H);

	paint(r, photo, 0xc0);
	paint(r, far_text, 0x00);
	paint(r, beside_photo, 0x00);
	show_with_photo(r, whole, photo);

	epdc_engine_run(&r->e);

	KUNIT_ASSERT_EQ(test, r->hw.count, 2);
	expect_submission(test, r, 0, EPDC_WAVE_GC16, true, photo);
	expect_submission(test, r, 1, EPDC_WAVE_GL16, false, rect(7, 7, 28, 16));
	KUNIT_EXPECT_NE(test, r->hw.updates[0].lut, r->hw.updates[1].lut);
	expect_wb_level(test, r, photo, 12, r->hw.updates[0].lut);
	expect_wb_level(test, r, far_text, 0, r->hw.updates[1].lut);
	expect_wb_level(test, r, beside_photo, 0, r->hw.updates[1].lut);
	expect_halo_pixel(test, r, 34, 20, r->hw.updates[1].lut);
	KUNIT_EXPECT_EQ(test, r->e.n.planned, 1);
	KUNIT_EXPECT_EQ(test, r->e.n.updates, 2);
	KUNIT_EXPECT_EQ(test, r->e.n.cleanings, 1);

	complete_lut(r, r->hw.updates[1].lut);
	expect_wb_settled(test, r, far_text, 0);
	expect_wb_level(test, r, photo, 12, r->hw.updates[0].lut);
	KUNIT_EXPECT_FALSE(test, epdc_engine_idle(&r->e));

	complete_lut(r, r->hw.updates[0].lut);
	expect_wb_settled(test, r, photo, 12);
	KUNIT_EXPECT_TRUE(test, epdc_engine_idle(&r->e));
}

static void image_with_blocked_part_waits_as_a_whole_then_starts_together(struct kunit *test)
{
	struct engine_rig *r = new_engine(test);
	struct epdc_rect busy_text = rect(16, 16, 8, 8);
	struct epdc_rect free_photo = rect(40, 40, 16, 16);
	struct epdc_rect whole = rect(0, 0, PANEL_W, PANEL_H);

	paint(r, busy_text, 0x00);
	show_area(r, busy_text);
	epdc_engine_run(&r->e);
	KUNIT_ASSERT_EQ(test, r->hw.count, 1);

	paint(r, busy_text, 0x80);
	paint(r, free_photo, 0xc0);
	show_with_photo(r, whole, free_photo);
	epdc_engine_run(&r->e);

	KUNIT_EXPECT_EQ(test, r->hw.count, 1);
	expect_wb_settled(test, r, free_photo, 15);

	complete_lut(r, r->hw.updates[0].lut);

	KUNIT_ASSERT_EQ(test, r->hw.count, 3);
	expect_submission(test, r, 1, EPDC_WAVE_GC16, true, free_photo);
	KUNIT_EXPECT_EQ(test, r->hw.updates[2].mode, EPDC_WAVE_GL16);
	expect_wb_level(test, r, busy_text, 8, r->hw.updates[2].lut);
}

static void sixty_four_scattered_changes_and_sixteen_photos_stay_two_updates(struct kunit *test)
{
	struct engine_rig *r = new_engine_with(test, 64, 64 * 320, &epdc_dwell_ed070kh3);
	struct epdc_rect *rects = kunit_kcalloc(test, 80, sizeof(*rects), GFP_KERNEL);
	struct epdc_show show_all = {
		.damage = rects, .ndamage = 80,
		.photos = rects + 64, .nphotos = 16,
	};
	u32 i;

	KUNIT_ASSERT_NOT_NULL(test, rects);
	for (i = 0; i < 64; i++)
		rects[i] = rect(0, 96 + i * 320, 1, 1);
	for (i = 0; i < 16; i++)
		rects[64 + i] = rect(32, 96 + i * 320, 16, 16);
	for (i = 0; i < 80; i++)
		paint(r, rects[i], i < 64 ? 0x00 : 0xc0);

	epdc_engine_show(&r->e, &show_all);
	epdc_engine_run(&r->e);

	KUNIT_ASSERT_EQ(test, r->hw.count, 2);
	KUNIT_EXPECT_EQ(test, r->hw.updates[0].mode, EPDC_WAVE_GC16);
	KUNIT_EXPECT_TRUE(test, r->hw.updates[0].full);
	KUNIT_EXPECT_EQ(test, r->hw.updates[1].mode, EPDC_WAVE_GL16);
	for (i = 0; i < 80; i++)
		expect_wb_level(test, r, rects[i], i < 64 ? 0 : 12,
				r->hw.updates[i < 64].lut);
}

static void images_past_queue_capacity_remain_as_damage_and_drain_without_loss(struct kunit *test)
{
	struct engine_rig *r = new_engine_with(test, 64, 64 * 40, &epdc_dwell_ed070kh3);
	u32 i;

	show_to_stay(r, rect(0, 0, 0, 0));
	epdc_engine_run(&r->e);
	KUNIT_ASSERT_EQ(test, r->hw.count, 1);

	for (i = 0; i < EPDC_SCHED_WAITING + 2; i++) {
		struct epdc_rect slot = rect(16, 64 * i + 16, 8, 8);

		paint(r, slot, 0x00);
		show_area(r, slot);
		epdc_engine_run(&r->e);
	}

	KUNIT_EXPECT_EQ(test, r->hw.count, 1);
	KUNIT_EXPECT_EQ(test, r->e.sched.nwaiting, EPDC_SCHED_WAITING);
	KUNIT_EXPECT_EQ(test, r->e.damage.n, 2);

	complete_lut(r, r->hw.updates[0].lut);

	KUNIT_EXPECT_EQ(test, r->hw.count, 1 + EPDC_SCHED_WAITING + 1);
	for (i = 0; i < EPDC_SCHED_WAITING + 2; i++)
		expect_wb_level(test, r, rect(16, 64 * i + 16, 8, 8), 0, -1);
}

static void damage_extending_beyond_panel_edge_is_clipped_to_panel(struct kunit *test)
{
	struct engine_rig *r = new_engine(test);
	struct epdc_rect corner = rect(60, 60, 4, 4);

	paint(r, corner, 0x00);
	show_area(r, rect(60, 60, 1000, 1000));

	epdc_engine_run(&r->e);

	KUNIT_ASSERT_EQ(test, r->hw.count, 1);
	expect_submission(test, r, 0, EPDC_WAVE_GL16, false, rect(59, 59, 5, 5));
	expect_wb_level(test, r, corner, 0, r->hw.updates[0].lut);
}

static void long_black_dwell_queues_two_pulse_updates_before_panel_idles(struct kunit *test)
{
	struct engine_rig *r = new_engine(test);
	struct epdc_rect box = rect(16, 16, 8, 8);
	u32 x, y, pulsed = 0, pulse_rounds;

	draw_and_run_at(r, box, 0x00, 100);
	KUNIT_EXPECT_EQ(test, finish_all_updates(r), 1);

	/* 600 s at 25 C on ed070kh3 -> share 22/16: all 64 pixels get pulse 1, 24 get pulse 2 */
	draw_and_run_at(r, box, 0xff, 700);
	KUNIT_EXPECT_EQ(test, r->hw.count, 2);
	KUNIT_EXPECT_EQ(test, r->e.n.pulses, 0);

	epdc_engine_done(&r->e, r->e.sched.luts);
	KUNIT_EXPECT_FALSE(test, epdc_engine_idle(&r->e));
	KUNIT_EXPECT_EQ(test, r->hw.idles, 1);

	epdc_engine_run(&r->e);

	KUNIT_ASSERT_EQ(test, r->hw.count, 3);
	expect_submission(test, r, 2, EPDC_WAVE_GL16, false, box);
	KUNIT_EXPECT_EQ(test, r->e.n.pulses, 1);
	KUNIT_EXPECT_EQ(test, r->e.n.updates, 2);
	for (y = 0; y < PANEL_H; y++)
		for (x = 0; x < PANEL_W; x++) {
			u16 word = r->shadow[y * PANEL_W + x];

			if (!EPDC_WB_LUT(word))
				continue;
			KUNIT_EXPECT_TRUE(test, epdc_rect_contains(box, x, y));
			KUNIT_EXPECT_EQ(test, word & 0x03ff,
					EPDC_WB_PTS_CLEAN | epdc_wb_idle(15));
			pulsed++;
		}
	KUNIT_EXPECT_EQ(test, pulsed, 64);

	pulse_rounds = finish_all_updates(r);
	KUNIT_EXPECT_EQ(test, pulse_rounds, 2);
	KUNIT_EXPECT_EQ(test, r->e.n.pulses, 2);
	KUNIT_EXPECT_TRUE(test, epdc_engine_idle(&r->e));
	expect_wb_settled(test, r, box, 15);
}

static void brief_black_dwell_queues_no_pulse_update(struct kunit *test)
{
	struct engine_rig *r = new_engine(test);
	struct epdc_rect box = rect(16, 16, 8, 8);

	draw_and_run_at(r, box, 0x00, 100);
	finish_all_updates(r);

	draw_and_run_at(r, box, 0xff, 101);

	KUNIT_EXPECT_EQ(test, finish_all_updates(r), 1);
	KUNIT_EXPECT_EQ(test, r->hw.count, 2);
	KUNIT_EXPECT_EQ(test, r->e.n.pulses, 0);
	KUNIT_EXPECT_TRUE(test, epdc_engine_idle(&r->e));
}

static void queued_dark_image_runs_before_pulse_and_cancels_pulse_debt(struct kunit *test)
{
	struct engine_rig *r = new_engine(test);
	struct epdc_rect box = rect(16, 16, 8, 8);

	draw_and_run_at(r, box, 0x00, 100);
	finish_all_updates(r);
	draw_and_run_at(r, box, 0xff, 700);

	draw_and_run_at(r, box, 0x00, 701);
	finish_all_updates(r);

	KUNIT_EXPECT_EQ(test, r->e.n.pulses, 0);
	expect_wb_settled(test, r, box, 0);
	KUNIT_EXPECT_TRUE(test, epdc_engine_idle(&r->e));
}

static void stay_cleaning_still_runs_dwell_pulses_on_pixels_brought_from_black(struct kunit *test)
{
	struct engine_rig *r = new_engine(test);
	struct epdc_rect box = rect(16, 16, 8, 8);
	u32 x, y, pulsed = 0;

	draw_and_run_at(r, box, 0x00, 100);
	finish_all_updates(r);

	epdc_engine_clock(&r->e, 700);
	paint(r, box, 0xff);
	show_to_stay(r, box);
	epdc_engine_run(&r->e);

	KUNIT_ASSERT_EQ(test, r->hw.count, 2);
	KUNIT_EXPECT_EQ(test, r->hw.updates[1].mode, EPDC_WAVE_GC16);
	KUNIT_EXPECT_TRUE(test, r->hw.updates[1].full);

	epdc_engine_done(&r->e, r->e.sched.luts);
	KUNIT_EXPECT_FALSE(test, epdc_engine_idle(&r->e));
	epdc_engine_run(&r->e);

	KUNIT_ASSERT_EQ(test, r->hw.count, 3);
	KUNIT_EXPECT_EQ(test, r->hw.updates[2].mode, EPDC_WAVE_GL16);
	for (y = 0; y < PANEL_H; y++)
		for (x = 0; x < PANEL_W; x++)
			if (EPDC_WB_LUT(r->shadow[y * PANEL_W + x])) {
				KUNIT_EXPECT_TRUE(test, epdc_rect_contains(box, x, y));
				pulsed++;
			}
	KUNIT_EXPECT_EQ(test, pulsed, 64);

	finish_all_updates(r);
	KUNIT_EXPECT_TRUE(test, epdc_engine_idle(&r->e));
	expect_wb_settled(test, r, rect(0, 0, PANEL_W, PANEL_H), 15);
}

static void disabling_compensation_suppresses_all_dwell_pulses(struct kunit *test)
{
	struct engine_rig *r = new_engine(test);
	struct epdc_rect box = rect(16, 16, 8, 8);

	r->e.compensate = false;
	draw_and_run_at(r, box, 0x00, 100);
	finish_all_updates(r);

	draw_and_run_at(r, box, 0xff, 5000);

	KUNIT_EXPECT_EQ(test, finish_all_updates(r), 1);
	KUNIT_EXPECT_EQ(test, r->e.n.pulses, 0);
}

/* regression: selection -> highlight lands cleanly regardless of pulse timing */
static void highlight_over_inverted_selection_lands_cleanly_at_every_phase(struct kunit *test)
{
	struct epdc_rect box = rect(16, 16, 8, 8);
	struct epdc_rect letters = rect(16, 16, 4, 8);
	struct epdc_rect around = rect(20, 16, 4, 8);
	u32 phase;

	for (phase = 0; phase < 3; phase++) {
		struct engine_rig *r = new_engine(test);

		draw_and_run_at(r, letters, 0x00, 10);
		finish_all_updates(r);

		epdc_engine_clock(&r->e, 100);
		paint(r, letters, 0xff);
		paint(r, around, 0x00);
		show_area(r, box);
		epdc_engine_run(&r->e);

		if (phase == 0) {
			finish_all_updates(r);
		} else if (phase == 1) {
			epdc_engine_done(&r->e, r->e.sched.luts);
			epdc_engine_run(&r->e);
			KUNIT_EXPECT_EQ(test, r->e.n.pulses, 1);
		}

		epdc_engine_clock(&r->e, 110);
		paint(r, letters, 0x00);
		paint(r, around, 0xd0);
		show_area(r, box);
		epdc_engine_run(&r->e);
		finish_all_updates(r);

		KUNIT_EXPECT_TRUE(test, epdc_engine_idle(&r->e));
		expect_wb_settled(test, r, letters, 0);
		expect_wb_settled(test, r, around, 13);
	}
}

static void warmer_panel_temperature_owes_fewer_dwell_pulses_than_cooler_panel(struct kunit *test)
{
	struct engine_rig *cool = new_engine(test);
	struct engine_rig *warm = new_engine(test);
	struct epdc_rect box = rect(16, 16, 8, 8);
	u32 owed_cool = 0, owed_warm = 0, i;

	cool->hw.temp_celsius = 25;
	draw_and_run_at(cool, box, 0x00, 100);
	finish_all_updates(cool);
	draw_and_run_at(cool, box, 0xff, 190);
	epdc_engine_done(&cool->e, cool->e.sched.luts);

	warm->hw.temp_celsius = 28;
	draw_and_run_at(warm, box, 0x00, 100);
	finish_all_updates(warm);
	draw_and_run_at(warm, box, 0xff, 190);
	epdc_engine_done(&warm->e, warm->e.sched.luts);

	for (i = 0; i < PANEL_W * PANEL_H; i++) {
		owed_cool += cool->e.wb.mark[i];
		owed_warm += warm->e.wb.mark[i];
	}

	KUNIT_EXPECT_GT(test, owed_warm, 0);
	KUNIT_EXPECT_LT(test, owed_warm, owed_cool);
}

static void unmeasured_panel_allocates_no_marks_and_runs_no_pulses(struct kunit *test)
{
	struct engine_rig *r = new_engine_with(test, PANEL_W, PANEL_H, NULL);
	struct epdc_rect box = rect(16, 16, 8, 8);

	KUNIT_EXPECT_NULL(test, r->e.wb.mark);

	draw_and_run_at(r, box, 0x00, 100);
	finish_all_updates(r);
	draw_and_run_at(r, box, 0xff, 5000);

	KUNIT_EXPECT_EQ(test, finish_all_updates(r), 1);
	KUNIT_EXPECT_EQ(test, r->e.n.pulses, 0);
}

static void power_failure_on_pulse_preserves_debt_and_runs_pulse_on_retry(struct kunit *test)
{
	struct engine_rig *r = new_engine(test);
	struct epdc_rect box = rect(16, 16, 8, 8);
	u32 x, y, pulsed = 0;

	draw_and_run_at(r, box, 0x00, 100);
	finish_all_updates(r);
	draw_and_run_at(r, box, 0xff, 700);
	epdc_engine_done(&r->e, r->e.sched.luts);

	r->hw.power_err = -EIO;
	epdc_engine_run(&r->e);

	KUNIT_EXPECT_EQ(test, r->hw.count, 2);
	KUNIT_EXPECT_EQ(test, r->e.n.power_failed, 1);
	KUNIT_EXPECT_EQ(test, r->e.n.pulses, 0);
	KUNIT_EXPECT_EQ(test, count_active_lut_words(&r->hw), 0);

	r->hw.power_err = 0;
	epdc_engine_run(&r->e);

	KUNIT_ASSERT_EQ(test, r->hw.count, 3);
	expect_submission(test, r, 2, EPDC_WAVE_GL16, false, box);
	KUNIT_EXPECT_EQ(test, r->e.n.pulses, 1);
	for (y = box.y; y < box.y + box.h; y++)
		for (x = box.x; x < box.x + box.w; x++)
			pulsed += EPDC_WB_LUT(r->shadow[y * PANEL_W + x]) != 0;
	KUNIT_EXPECT_EQ(test, pulsed, 64);

	finish_all_updates(r);
	KUNIT_EXPECT_EQ(test, r->e.n.pulses, 2);
	KUNIT_EXPECT_TRUE(test, epdc_engine_idle(&r->e));
}

static void halo_on_owed_white_pixel_outside_update_queues_no_empty_pulse(struct kunit *test)
{
	struct engine_rig *r = new_engine(test);
	struct epdc_rect box = rect(16, 16, 8, 8);

	r->e.wb.mark[16 * PANEL_W + 15] = 1;
	paint(r, box, 0x00);
	show_area(r, box);
	epdc_engine_run(&r->e);

	complete_lut(r, r->hw.updates[0].lut);

	KUNIT_EXPECT_EQ(test, r->e.wb.mark[16 * PANEL_W + 15], 0);
	KUNIT_EXPECT_EQ(test, r->e.n.pulses, 0);
	KUNIT_EXPECT_EQ(test, r->hw.count, 1);
	KUNIT_EXPECT_TRUE(test, epdc_engine_idle(&r->e));
}

static struct kunit_case epdc_engine_test_cases[] = {
	KUNIT_CASE(initial_panel_is_idle_white_and_touches_no_hardware),
	KUNIT_CASE(show_only_records_damage_while_run_wakes_merges_submits_and_settles),
	KUNIT_CASE(sub_level_change_wakes_and_submits_nothing),
	KUNIT_CASE(waiting_update_keeps_own_levels_before_later_image_is_planned),
	KUNIT_CASE(rapid_commits_skip_intermediate_images_and_show_final_state),
	KUNIT_CASE(stay_cleans_whole_panel_even_without_damage),
	KUNIT_CASE(stay_waits_for_earlier_updates_then_cleans_resulting_image),
	KUNIT_CASE(image_replacing_unplanned_stay_does_not_clean_whole_panel),
	KUNIT_CASE(appearing_photo_cleans_and_disappearing_photo_is_ordinary),
	KUNIT_CASE(power_failure_reverts_pixels_requeues_job_and_retries_on_next_run),
	KUNIT_CASE(update_uses_temperature_reread_after_supply_turns_on),
	KUNIT_CASE(engine_reports_stalled_only_when_work_waits_with_no_running_lut),
	KUNIT_CASE(temperature_read_failure_keeps_last_range_and_increments_counter),
	KUNIT_CASE(watchdog_settles_only_luts_no_longer_active_in_hardware),
	KUNIT_CASE(update_whose_wb_pixels_already_match_target_submits_nothing),
	KUNIT_CASE(damage_overflow_and_out_of_bounds_rects_update_all_changes),
	KUNIT_CASE(photo_and_text_submit_together_with_disjoint_pixel_ownership),
	KUNIT_CASE(image_with_blocked_part_waits_as_a_whole_then_starts_together),
	KUNIT_CASE(sixty_four_scattered_changes_and_sixteen_photos_stay_two_updates),
	KUNIT_CASE(images_past_queue_capacity_remain_as_damage_and_drain_without_loss),
	KUNIT_CASE(damage_extending_beyond_panel_edge_is_clipped_to_panel),
	KUNIT_CASE(long_black_dwell_queues_two_pulse_updates_before_panel_idles),
	KUNIT_CASE(brief_black_dwell_queues_no_pulse_update),
	KUNIT_CASE(queued_dark_image_runs_before_pulse_and_cancels_pulse_debt),
	KUNIT_CASE(stay_cleaning_still_runs_dwell_pulses_on_pixels_brought_from_black),
	KUNIT_CASE(disabling_compensation_suppresses_all_dwell_pulses),
	KUNIT_CASE(highlight_over_inverted_selection_lands_cleanly_at_every_phase),
	KUNIT_CASE(warmer_panel_temperature_owes_fewer_dwell_pulses_than_cooler_panel),
	KUNIT_CASE(unmeasured_panel_allocates_no_marks_and_runs_no_pulses),
	KUNIT_CASE(power_failure_on_pulse_preserves_debt_and_runs_pulse_on_retry),
	KUNIT_CASE(halo_on_owed_white_pixel_outside_update_queues_no_empty_pulse),
	{}
};

static struct kunit_suite epdc_engine_test_suite = {
	.name = "libra-epdc-engine",
	.test_cases = epdc_engine_test_cases,
};

kunit_test_suite(epdc_engine_test_suite);

MODULE_DESCRIPTION("KUnit tests of the libra-epdc engine");
MODULE_LICENSE("GPL");
MODULE_IMPORT_NS("EXPORTED_FOR_KUNIT_TESTING");
