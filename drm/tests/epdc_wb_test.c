// SPDX-License-Identifier: GPL-2.0
/*
 * Copyright (C) 2026 Kuersat Akmaz
 *
 * KUnit tests of epdc_wb: working-buffer merges, REAGL halos, settle, revert and S35 dwell marks.
 */
#include <kunit/test.h>
#include <linux/bits.h>

#include "../epdc_dwell.h"
#include "../epdc_wb.h"

#define LEVEL_BLACK	0
#define LEVEL_DARK_GRAY	4
#define LEVEL_MID_GRAY	8
#define LEVEL_WHITE	15

#define GRAY_BLACK	0x00
#define GRAY_MID	0x80
#define GRAY_WHITE	0xff

#define WORD(lut, pts, np, cp) ((u16)((lut) << 10 | (pts) | (np) << 4 | (cp)))

/* simple curve for wb unit tests: 0 up to 2 s, 5/16 at 12 s, 17/16 from 600 s */
static const struct epdc_dwell_curve test_curve = {
	.from_celsius = 20,
	.at = {
		{ 2, 0 }, { 12, 5 }, { 60, 10 }, { 300, 16 },
		{ 600, 17 }, { 900, 18 }, { 2700, 19 },
	},
};

struct wb_panel {
	struct epdc_wb b;
	u8 *target;
	u32 now;
	struct epdc_wb_dose dose;
};

static struct epdc_rect rect(u32 x, u32 y, u32 w, u32 h)
{
	return (struct epdc_rect){ x, y, w, h };
}

static struct epdc_rect whole_panel(const struct wb_panel *p)
{
	return rect(0, 0, p->b.w, p->b.h);
}

static struct wb_panel *new_wb_panel(struct kunit *test, u32 w, u32 h)
{
	struct wb_panel *p = kunit_kzalloc(test, sizeof(*p), GFP_KERNEL);

	KUNIT_ASSERT_NOT_NULL(test, p);
	p->b.w = w;
	p->b.h = h;
	p->b.wb = kunit_kcalloc(test, w * h, sizeof(u16), GFP_KERNEL);
	p->b.shadow = kunit_kcalloc(test, w * h, sizeof(u16), GFP_KERNEL);
	p->target = kunit_kzalloc(test, w * h, GFP_KERNEL);
	KUNIT_ASSERT_NOT_NULL(test, p->b.wb);
	KUNIT_ASSERT_NOT_NULL(test, p->b.shadow);
	KUNIT_ASSERT_NOT_NULL(test, p->target);
	memset(p->target, GRAY_WHITE, w * h);
	epdc_wb_init(&p->b);
	return p;
}

static struct wb_panel *new_marked_panel(struct kunit *test, u32 w, u32 h)
{
	struct wb_panel *p = new_wb_panel(test, w, h);

	p->b.mark = kunit_kcalloc(test, w * h, sizeof(u16), GFP_KERNEL);
	KUNIT_ASSERT_NOT_NULL(test, p->b.mark);
	return p;
}

static void fill_wb_idle(struct wb_panel *p, u32 level)
{
	u16 word = epdc_wb_idle(level);
	u32 i;

	for (i = 0; i < p->b.w * p->b.h; i++) {
		p->b.wb[i] = word;
		p->b.shadow[i] = word;
	}
}

static void set_wb_word(struct wb_panel *p, u32 x, u32 y, u16 word)
{
	u32 i = y * p->b.w + x;

	p->b.wb[i] = word;
	p->b.shadow[i] = word;
}

static void set_target(struct wb_panel *p, u32 x, u32 y, u8 gray)
{
	p->target[y * p->b.w + x] = gray;
}

static struct epdc_merge merge_partial(struct wb_panel *p, struct epdc_rect area, u32 lut,
				       u64 running)
{
	return epdc_wb_merge(&p->b, p->target, area, lut, false, running);
}

static struct epdc_merge merge_full(struct wb_panel *p, struct epdc_rect area, u32 lut,
				    u64 running)
{
	return epdc_wb_merge(&p->b, p->target, area, lut, true, running);
}

static u32 settle_plain(struct wb_panel *p, struct epdc_rect area, u32 lut)
{
	return epdc_wb_settle(&p->b, area, lut, p->now, NULL, NULL);
}

static u32 settle_with_dwell(struct wb_panel *p, struct epdc_rect area, u32 lut, u32 flash,
			     u32 *owed)
{
	p->dose = (struct epdc_wb_dose){ .curve = &test_curve, .flash = flash };
	return epdc_wb_settle(&p->b, area, lut, p->now, &p->dose, owed);
}

static u32 drive_pixel_at(struct wb_panel *p, u32 x, u32 y, u32 level, u32 now, u32 lut)
{
	u32 owed = 0;

	p->now = now;
	set_target(p, x, y, (u8)(level << 4));
	merge_partial(p, whole_panel(p), lut, 0);
	settle_with_dwell(p, whole_panel(p), lut, 0, &owed);
	return owed;
}

static u32 drive_pixel_without_compensation(struct wb_panel *p, u32 x, u32 y, u32 level, u32 now,
					    u32 lut)
{
	u32 owed = 0;

	p->now = now;
	set_target(p, x, y, (u8)(level << 4));
	merge_partial(p, whole_panel(p), lut, 0);
	epdc_wb_settle(&p->b, whole_panel(p), lut, p->now, NULL, &owed);
	return owed;
}

static void expect_word_at(struct kunit *test, const struct wb_panel *p, u32 x, u32 y,
			   u16 expected)
{
	u32 i = y * p->b.w + x;

	KUNIT_EXPECT_EQ_MSG(test, p->b.wb[i], expected,
			    "wb(%u,%u): expected 0x%04x, got 0x%04x", x, y, expected, p->b.wb[i]);
	KUNIT_EXPECT_EQ_MSG(test, p->b.shadow[i], expected,
			    "shadow(%u,%u): expected 0x%04x, got 0x%04x",
			    x, y, expected, p->b.shadow[i]);
}

static void expect_pixel_driven(struct kunit *test, const struct wb_panel *p, u32 x, u32 y,
				u32 lut, u32 to_level, u32 from_level)
{
	expect_word_at(test, p, x, y, WORD(lut, 0, to_level, from_level));
}

static void expect_pixel_halo(struct kunit *test, const struct wb_panel *p, u32 x, u32 y, u32 lut)
{
	expect_word_at(test, p, x, y, WORD(lut, EPDC_WB_PTS_CLEAN, LEVEL_WHITE, LEVEL_WHITE));
}

static void expect_pixel_idle(struct kunit *test, const struct wb_panel *p, u32 x, u32 y,
			      u32 level)
{
	expect_word_at(test, p, x, y, epdc_wb_idle(level));
}

static void expect_rect(struct kunit *test, struct epdc_rect actual, struct epdc_rect expected)
{
	KUNIT_EXPECT_EQ(test, actual.x, expected.x);
	KUNIT_EXPECT_EQ(test, actual.y, expected.y);
	KUNIT_EXPECT_EQ(test, actual.w, expected.w);
	KUNIT_EXPECT_EQ(test, actual.h, expected.h);
}

static void init_fills_working_buffer_and_shadow_with_vendor_white(struct kunit *test)
{
	struct wb_panel *p = new_wb_panel(test, 8, 6);
	u32 x, y;

	KUNIT_EXPECT_EQ(test, EPDC_WB_WHITE, 0x00f0);
	for (y = 0; y < 6; y++)
		for (x = 0; x < 8; x++)
			expect_word_at(test, p, x, y, EPDC_WB_WHITE);
}

static void partial_merge_drives_only_changed_pixels(struct kunit *test)
{
	struct wb_panel *p = new_wb_panel(test, 8, 6);
	struct epdc_merge unchanged, merged;

	unchanged = merge_partial(p, whole_panel(p), 3, 0);
	KUNIT_EXPECT_EQ(test, unchanged.changed, 0);
	KUNIT_EXPECT_EQ(test, unchanged.busy, 0);

	set_target(p, 1, 2, GRAY_BLACK);
	merged = merge_partial(p, whole_panel(p), 3, 0);

	KUNIT_EXPECT_EQ(test, merged.changed, 1);
	expect_pixel_driven(test, p, 1, 2, 3, LEVEL_BLACK, LEVEL_WHITE);
}

static void full_merge_takes_all_free_pixels_and_skips_pixels_of_running_luts(struct kunit *test)
{
	struct wb_panel *p = new_wb_panel(test, 8, 6);
	struct epdc_merge merged;

	set_target(p, 1, 2, GRAY_BLACK);
	merge_partial(p, whole_panel(p), 3, 0);

	set_target(p, 1, 2, GRAY_MID);
	merged = merge_full(p, whole_panel(p), 4, BIT_ULL(3));

	KUNIT_EXPECT_EQ(test, merged.busy, 1);
	KUNIT_EXPECT_EQ(test, merged.changed, 47);
	expect_pixel_driven(test, p, 1, 2, 3, LEVEL_BLACK, LEVEL_WHITE);
	expect_pixel_driven(test, p, 0, 0, 4, LEVEL_WHITE, LEVEL_WHITE);
}

static void settle_rests_only_finished_lut_pixels_and_keeps_other_luts_running(struct kunit *test)
{
	struct wb_panel *p = new_wb_panel(test, 8, 6);
	struct epdc_merge next_merge;

	set_target(p, 1, 2, GRAY_BLACK);
	merge_partial(p, whole_panel(p), 3, 0);
	set_target(p, 1, 2, GRAY_MID);
	merge_full(p, whole_panel(p), 4, BIT_ULL(3));

	KUNIT_EXPECT_EQ(test, settle_plain(p, whole_panel(p), 3), 1);
	expect_pixel_idle(test, p, 1, 2, LEVEL_BLACK);
	KUNIT_EXPECT_EQ(test, EPDC_WB_LUT(p->b.wb[0]), 4);

	KUNIT_EXPECT_EQ(test, settle_plain(p, whole_panel(p), 4), 47);
	expect_pixel_idle(test, p, 0, 0, LEVEL_WHITE);

	next_merge = merge_partial(p, whole_panel(p), 5, 0);
	KUNIT_EXPECT_EQ(test, next_merge.changed, 1);
	expect_pixel_driven(test, p, 1, 2, 5, LEVEL_MID_GRAY, LEVEL_BLACK);
}

static void merge_clears_stale_transition_state_bits_on_taken_pixel(struct kunit *test)
{
	struct wb_panel *p = new_wb_panel(test, 8, 6);
	struct epdc_merge merged;

	set_wb_word(p, 0, 0, 0x0300 | epdc_wb_idle(LEVEL_WHITE));
	set_target(p, 0, 0, GRAY_BLACK);

	merged = merge_partial(p, rect(0, 0, 1, 1), 6, 0);

	KUNIT_EXPECT_EQ(test, merged.changed, 1);
	expect_pixel_driven(test, p, 0, 0, 6, LEVEL_BLACK, LEVEL_WHITE);
}

static void tiled_merge_larger_than_one_tile_takes_every_pixel_once(struct kunit *test)
{
	struct wb_panel *p = new_wb_panel(test, 100, 70);
	struct epdc_rect big_area = rect(3, 5, 90, 60);
	struct epdc_merge merged;
	u32 i, lut9_pixels = 0;

	memset(p->target, GRAY_BLACK, 100 * 70);

	merged = merge_partial(p, big_area, 9, 0);

	for (i = 0; i < 7000; i++)
		lut9_pixels += EPDC_WB_LUT(p->b.wb[i]) == 9;
	KUNIT_EXPECT_EQ(test, merged.changed, 5400);
	KUNIT_EXPECT_EQ(test, lut9_pixels, 5400);
}

static void merge_and_halo_boxes_bound_only_the_pixels_actually_assigned(struct kunit *test)
{
	struct wb_panel *p = new_wb_panel(test, 100, 70);
	struct epdc_merge unchanged, merged, halo;

	unchanged = merge_partial(p, whole_panel(p), 3, 0);
	KUNIT_EXPECT_TRUE(test, epdc_rect_empty(unchanged.box));

	set_target(p, 40, 10, GRAY_BLACK);
	set_target(p, 7, 50, GRAY_BLACK);
	set_target(p, 90, 33, GRAY_BLACK);

	merged = merge_partial(p, whole_panel(p), 3, 0);
	halo = epdc_wb_halo(&p->b, rect(0, 0, 50, 20), 3, BIT_ULL(3));

	KUNIT_EXPECT_EQ(test, merged.changed, 3);
	expect_rect(test, merged.box, rect(7, 10, 84, 41));
	KUNIT_EXPECT_EQ(test, halo.cleaned, 4);
	expect_rect(test, halo.box, rect(39, 9, 3, 3));
}

static void reagl_halo_marks_four_white_neighbours_with_table1_and_settles_them(struct kunit *test)
{
	struct wb_panel *p = new_wb_panel(test, 8, 6);
	struct epdc_rect center = rect(3, 2, 1, 1);
	struct epdc_rect with_halo = rect(2, 1, 3, 3);
	struct epdc_merge merged, halo, second_halo;

	set_target(p, 3, 2, GRAY_BLACK);
	set_target(p, 1, 2, GRAY_BLACK);

	merged = merge_partial(p, center, 7, 0);
	halo = epdc_wb_halo(&p->b, center, 7, BIT_ULL(7));
	second_halo = epdc_wb_halo(&p->b, with_halo, 7, BIT_ULL(7));

	KUNIT_EXPECT_EQ(test, merged.changed, 1);
	KUNIT_EXPECT_EQ(test, halo.cleaned, 4);
	KUNIT_EXPECT_EQ(test, second_halo.cleaned, 0);
	expect_rect(test, halo.box, with_halo);
	expect_pixel_driven(test, p, 3, 2, 7, LEVEL_BLACK, LEVEL_WHITE);
	expect_pixel_halo(test, p, 2, 2, 7);
	expect_pixel_halo(test, p, 4, 2, 7);
	expect_pixel_halo(test, p, 3, 1, 7);
	expect_pixel_halo(test, p, 3, 3, 7);
	expect_word_at(test, p, 2, 1, EPDC_WB_WHITE);
	expect_word_at(test, p, 4, 3, EPDC_WB_WHITE);
	expect_word_at(test, p, 1, 2, EPDC_WB_WHITE);

	KUNIT_EXPECT_EQ(test, settle_plain(p, with_halo, 7), 5);
	expect_pixel_idle(test, p, 2, 2, LEVEL_WHITE);
	expect_pixel_idle(test, p, 3, 2, LEVEL_BLACK);
}

static void reagl_halo_skips_neighbours_owned_by_another_running_lut(struct kunit *test)
{
	struct wb_panel *p = new_wb_panel(test, 8, 6);
	struct epdc_rect want = rect(3, 1, 1, 2);
	u64 running = BIT_ULL(9) | BIT_ULL(10);
	struct epdc_merge merged, halo;

	fill_wb_idle(p, LEVEL_WHITE);
	set_wb_word(p, 4, 1, WORD(9, 0, LEVEL_WHITE, LEVEL_BLACK));
	set_target(p, 3, 1, GRAY_MID);

	merged = merge_partial(p, want, 10, running);
	halo = epdc_wb_halo(&p->b, want, 10, running);

	KUNIT_EXPECT_EQ(test, merged.changed, 1);
	KUNIT_EXPECT_EQ(test, halo.cleaned, 3);
	KUNIT_EXPECT_EQ(test, halo.busy, 1);
	expect_pixel_driven(test, p, 4, 1, 9, LEVEL_WHITE, LEVEL_BLACK);
	expect_pixel_driven(test, p, 3, 1, 10, LEVEL_MID_GRAY, LEVEL_WHITE);
	expect_pixel_halo(test, p, 3, 0, 10);
	expect_pixel_halo(test, p, 3, 2, 10);
}

static void reagl_halo_in_full_update_cleans_white_neighbours_of_black_to_black(struct kunit *test)
{
	struct wb_panel *p = new_wb_panel(test, 8, 6);
	struct epdc_merge merged, halo;

	fill_wb_idle(p, LEVEL_WHITE);
	set_wb_word(p, 0, 0, epdc_wb_idle(LEVEL_BLACK));
	set_target(p, 0, 0, GRAY_BLACK);

	merged = merge_full(p, whole_panel(p), 11, 0);
	halo = epdc_wb_halo(&p->b, whole_panel(p), 11, BIT_ULL(11));

	KUNIT_EXPECT_EQ(test, merged.changed, 48);
	expect_rect(test, merged.box, whole_panel(p));
	KUNIT_EXPECT_EQ(test, halo.cleaned, 2);
	expect_pixel_driven(test, p, 0, 0, 11, LEVEL_BLACK, LEVEL_BLACK);
	expect_pixel_halo(test, p, 1, 0, 11);
	expect_pixel_halo(test, p, 0, 1, 11);
	expect_pixel_driven(test, p, 1, 1, 11, LEVEL_WHITE, LEVEL_WHITE);
}

static void reagl_halo_crosses_own_rects_but_leaves_cleaning_lut_alone(struct kunit *test)
{
	struct wb_panel *p = new_wb_panel(test, 16, 6);
	struct epdc_rect left = rect(0, 0, 8, 6);
	struct epdc_rect right = rect(8, 0, 8, 6);
	struct epdc_rect cover = rect(12, 2, 2, 2);
	u64 running = BIT_ULL(1) | BIT_ULL(2);
	struct epdc_merge left_halo, right_halo;

	set_target(p, 7, 2, GRAY_BLACK);
	set_target(p, 11, 2, GRAY_BLACK);

	merge_full(p, cover, 1, running);
	merge_partial(p, left, 2, running);
	merge_partial(p, right, 2, running);
	left_halo = epdc_wb_halo(&p->b, left, 2, running);
	right_halo = epdc_wb_halo(&p->b, right, 2, running);

	expect_pixel_halo(test, p, 8, 2, 2);
	KUNIT_EXPECT_EQ(test, left_halo.cleaned, 4);
	expect_pixel_driven(test, p, 12, 2, 1, LEVEL_WHITE, LEVEL_WHITE);
	KUNIT_EXPECT_EQ(test, right_halo.cleaned, 3);
	KUNIT_EXPECT_EQ(test, right_halo.busy, 1);
}

static void revert_restores_merged_and_halo_pixels_without_touching_other_luts(struct kunit *test)
{
	struct wb_panel *p = new_wb_panel(test, 8, 6);
	u64 running = BIT_ULL(9) | BIT_ULL(3);
	u32 reverted;

	fill_wb_idle(p, LEVEL_WHITE);
	set_wb_word(p, 5, 0, epdc_wb_idle(LEVEL_DARK_GRAY));
	set_wb_word(p, 0, 5, WORD(9, 0, LEVEL_BLACK, LEVEL_WHITE));
	set_target(p, 5, 0, GRAY_BLACK);
	set_target(p, 4, 2, GRAY_MID);

	merge_partial(p, whole_panel(p), 3, running);
	epdc_wb_halo(&p->b, whole_panel(p), 3, running);
	expect_pixel_driven(test, p, 5, 0, 3, LEVEL_BLACK, LEVEL_DARK_GRAY);
	expect_pixel_halo(test, p, 5, 2, 3);

	reverted = epdc_wb_revert(&p->b, whole_panel(p), 3);

	KUNIT_EXPECT_EQ(test, reverted, 9);
	expect_pixel_idle(test, p, 5, 0, LEVEL_DARK_GRAY);
	expect_pixel_idle(test, p, 4, 2, LEVEL_WHITE);
	expect_pixel_idle(test, p, 5, 2, LEVEL_WHITE);
	expect_pixel_driven(test, p, 0, 5, 9, LEVEL_BLACK, LEVEL_WHITE);

	merge_partial(p, whole_panel(p), 3, running);
	expect_pixel_driven(test, p, 5, 0, 3, LEVEL_BLACK, LEVEL_DARK_GRAY);
	expect_pixel_driven(test, p, 4, 2, 3, LEVEL_MID_GRAY, LEVEL_WHITE);
}

static void pixel_returning_to_white_after_long_black_dwell_owes_pulses(struct kunit *test)
{
	struct wb_panel *p = new_marked_panel(test, 8, 8);
	u32 owed_going_black, owed_going_white;

	owed_going_black = drive_pixel_at(p, 4, 4, LEVEL_BLACK, 100, 3);
	owed_going_white = drive_pixel_at(p, 4, 4, LEVEL_WHITE, 700, 3);

	KUNIT_EXPECT_EQ(test, owed_going_black, 0);
	/* 600 s on test_curve -> share 17/16; (4,4) has Bayer threshold 0 -> 2 pulses */
	KUNIT_EXPECT_EQ(test, owed_going_white, 2);
	KUNIT_EXPECT_EQ(test, p->b.mark[4 * 8 + 4], 2);
	expect_pixel_idle(test, p, 4, 4, LEVEL_WHITE);
}

static void driving_pixel_black_again_clears_debt_and_brief_dwell_owes_nothing(struct kunit *test)
{
	struct wb_panel *p = new_marked_panel(test, 8, 8);
	u32 owed_after_1s;

	drive_pixel_at(p, 4, 4, LEVEL_BLACK, 100, 3);
	drive_pixel_at(p, 4, 4, LEVEL_WHITE, 700, 3);

	KUNIT_EXPECT_EQ(test, drive_pixel_at(p, 4, 4, LEVEL_BLACK, 800, 3), 0);
	owed_after_1s = drive_pixel_at(p, 4, 4, LEVEL_WHITE, 801, 3);

	KUNIT_EXPECT_EQ(test, owed_after_1s, 0);
	KUNIT_EXPECT_EQ(test, p->b.mark[4 * 8 + 4], 0);
}

static void settling_without_dose_leaves_no_debt_after_long_dwell(struct kunit *test)
{
	struct wb_panel *p = new_marked_panel(test, 8, 8);
	u32 owed;

	drive_pixel_at(p, 4, 4, LEVEL_BLACK, 900, 3);

	owed = drive_pixel_without_compensation(p, 4, 4, LEVEL_WHITE, 5000, 3);

	KUNIT_EXPECT_EQ(test, owed, 0);
	KUNIT_EXPECT_EQ(test, p->b.mark[4 * 8 + 4], 0);
}

static void pixel_coming_to_white_from_gray_owes_no_pulses(struct kunit *test)
{
	struct wb_panel *p = new_marked_panel(test, 8, 8);
	u32 owed_to_gray, owed_to_white;

	drive_pixel_at(p, 4, 4, LEVEL_BLACK, 6000, 3);

	owed_to_gray = drive_pixel_at(p, 4, 4, LEVEL_DARK_GRAY, 6500, 3);
	owed_to_white = drive_pixel_at(p, 4, 4, LEVEL_WHITE, 9000, 3);

	KUNIT_EXPECT_EQ(test, owed_to_gray, 0);
	KUNIT_EXPECT_EQ(test, owed_to_white, 0);
	KUNIT_EXPECT_EQ(test, p->b.mark[4 * 8 + 4], 0);
}

static void full_update_driving_black_to_black_resets_dwell_clock(struct kunit *test)
{
	struct wb_panel *p = new_marked_panel(test, 8, 8);
	u32 owed_1s_after_refresh;

	drive_pixel_at(p, 4, 4, LEVEL_BLACK, 10000, 3);

	p->now = 10500;
	merge_full(p, whole_panel(p), 4, 0);
	settle_plain(p, whole_panel(p), 4);
	owed_1s_after_refresh = drive_pixel_at(p, 4, 4, LEVEL_WHITE, 10501, 3);

	KUNIT_EXPECT_EQ(test, owed_1s_after_refresh, 0);
}

static void medium_dwell_over_8x8_area_distributes_exact_share_of_pulses(struct kunit *test)
{
	struct wb_panel *p = new_marked_panel(test, 8, 8);
	u32 owed = 0;

	p->now = 50;
	memset(p->target, GRAY_BLACK, 64);
	merge_partial(p, whole_panel(p), 3, 0);
	settle_with_dwell(p, whole_panel(p), 3, 0, &owed);
	KUNIT_EXPECT_EQ(test, owed, 0);

	p->now = 62;
	memset(p->target, GRAY_WHITE, 64);
	merge_partial(p, whole_panel(p), 3, 0);
	settle_with_dwell(p, whole_panel(p), 3, 0, &owed);

	/* 12 s on test_curve -> share 5/16 across four 4x4 blocks = 20 pulses */
	KUNIT_EXPECT_EQ(test, owed, 20);
}

static void pulse_drives_only_idle_white_pixels_with_debt_and_counts_down(struct kunit *test)
{
	struct wb_panel *p = new_marked_panel(test, 8, 8);
	struct epdc_merge first_pulse, second_pulse, third_pulse;
	u32 remaining = 0;

	p->b.mark[4 * 8 + 4] = 2;
	p->b.mark[4 * 8 + 5] = 1;
	set_wb_word(p, 1, 1, epdc_wb_idle(LEVEL_BLACK));
	p->b.mark[1 * 8 + 1] = epdc_dwell_stamp(77);
	set_wb_word(p, 2, 1, WORD(5, 0, LEVEL_WHITE, LEVEL_BLACK));
	p->b.mark[1 * 8 + 2] = epdc_dwell_stamp(77);

	first_pulse = epdc_wb_pulse(&p->b, whole_panel(p), 7);

	KUNIT_EXPECT_EQ(test, first_pulse.cleaned, 2);
	KUNIT_EXPECT_EQ(test, first_pulse.changed, 0);
	expect_rect(test, first_pulse.box, rect(4, 4, 2, 1));
	expect_pixel_halo(test, p, 4, 4, 7);
	expect_pixel_halo(test, p, 5, 4, 7);
	expect_pixel_idle(test, p, 1, 1, LEVEL_BLACK);
	expect_pixel_driven(test, p, 2, 1, 5, LEVEL_WHITE, LEVEL_BLACK);
	KUNIT_EXPECT_EQ(test, p->b.mark[1 * 8 + 1], epdc_dwell_stamp(77));
	expect_word_at(test, p, 0, 0, EPDC_WB_WHITE);

	KUNIT_EXPECT_EQ(test, settle_with_dwell(p, whole_panel(p), 7, 0, &remaining), 2);
	KUNIT_EXPECT_EQ(test, remaining, 1);
	expect_pixel_idle(test, p, 4, 4, LEVEL_WHITE);
	KUNIT_EXPECT_EQ(test, p->b.mark[4 * 8 + 4], 1);
	KUNIT_EXPECT_EQ(test, p->b.mark[4 * 8 + 5], 0);

	second_pulse = epdc_wb_pulse(&p->b, whole_panel(p), 7);
	remaining = 0;
	settle_with_dwell(p, whole_panel(p), 7, 0, &remaining);
	KUNIT_EXPECT_EQ(test, second_pulse.cleaned, 1);
	KUNIT_EXPECT_EQ(test, remaining, 0);

	third_pulse = epdc_wb_pulse(&p->b, whole_panel(p), 7);
	KUNIT_EXPECT_EQ(test, third_pulse.cleaned, 0);
	KUNIT_EXPECT_TRUE(test, epdc_rect_empty(third_pulse.box));
}

static void cleaning_flash_adds_its_share_to_black_pixels_even_after_brief_dwell(struct kunit *test)
{
	struct wb_panel *p = new_marked_panel(test, 8, 8);
	const u32 flash_share = 9;
	u32 owed = 0;

	p->now = 50;
	memset(p->target, GRAY_BLACK, 32);
	merge_partial(p, whole_panel(p), 3, 0);
	settle_with_dwell(p, whole_panel(p), 3, 0, &owed);

	p->now = 51;
	memset(p->target, GRAY_WHITE, 64);
	merge_full(p, whole_panel(p), 4, 0);
	settle_with_dwell(p, whole_panel(p), 4, flash_share, &owed);

	/* upper half is two 4x4 blocks (2 * 9 = 18); flashed white lower half owes 0 */
	KUNIT_EXPECT_EQ(test, owed, 18);
	KUNIT_EXPECT_EQ(test, p->b.mark[4 * 8 + 0], 0);
}

static void cleaning_flash_adds_on_top_of_long_dwell_share(struct kunit *test)
{
	struct wb_panel *p = new_marked_panel(test, 8, 8);
	const u32 flash_share = 9;
	u32 owed = 0;

	p->now = 100;
	memset(p->target, GRAY_BLACK, 32);
	merge_partial(p, whole_panel(p), 3, 0);
	settle_plain(p, whole_panel(p), 3);

	p->now = 700;
	memset(p->target, GRAY_WHITE, 64);
	merge_full(p, whole_panel(p), 4, 0);
	settle_with_dwell(p, whole_panel(p), 4, flash_share, &owed);

	/* 600 s (17) + flash (9) = 26/16; (0,0) has Bayer threshold 0 -> 2 pulses */
	KUNIT_EXPECT_EQ(test, p->b.mark[0], 2);
}

static void periodic_keep_holds_black_stamps_old_and_leaves_white_debts_alone(struct kunit *test)
{
	struct wb_panel *p = new_marked_panel(test, 8, 8);
	u32 now;

	drive_pixel_at(p, 3, 0, LEVEL_BLACK, 1000, 3);
	p->b.mark[2 * 8 + 4] = 1;

	for (now = 11000; now < 201000; now += 10000) {
		p->now = now;
		epdc_wb_keep(&p->b, p->now, 10000);
		KUNIT_EXPECT_GE(test, epdc_dwell_age(p->b.mark[3], now), 10000);
	}

	KUNIT_EXPECT_EQ(test, p->b.mark[2 * 8 + 4], 1);
	KUNIT_EXPECT_GE(test, drive_pixel_at(p, 3, 0, LEVEL_WHITE, 201000, 3), 1);
}

static void keep_after_long_sleep_marks_wrapped_black_stamps_as_old(struct kunit *test)
{
	struct wb_panel *p = new_marked_panel(test, 8, 8);
	u32 slept_past_16bit_wrap = 0x10000 + 60;

	drive_pixel_at(p, 3, 0, LEVEL_BLACK, 1000, 3);
	p->b.mark[2 * 8 + 4] = 1;

	p->now = 1000 + slept_past_16bit_wrap;
	epdc_wb_keep(&p->b, p->now, slept_past_16bit_wrap);

	KUNIT_EXPECT_GE(test, epdc_dwell_age(p->b.mark[3], p->now), EPDC_DWELL_OLD);
	KUNIT_EXPECT_EQ(test, p->b.mark[2 * 8 + 4], 1);
	KUNIT_EXPECT_GE(test, drive_pixel_at(p, 3, 0, LEVEL_WHITE, p->now, 3), 1);
}

static void panel_without_mark_array_records_no_debts_and_pulses_nothing(struct kunit *test)
{
	struct wb_panel *p = new_wb_panel(test, 8, 8);

	drive_pixel_at(p, 5, 0, LEVEL_BLACK, 10, 3);

	KUNIT_EXPECT_EQ(test, drive_pixel_at(p, 5, 0, LEVEL_WHITE, 5000, 3), 0);
	KUNIT_EXPECT_EQ(test, epdc_wb_pulse(&p->b, whole_panel(p), 7).cleaned, 0);
	epdc_wb_keep(&p->b, p->now, 0);
}

static void revert_preserves_pulse_debt_and_black_dwell_stamp(struct kunit *test)
{
	struct wb_panel *p = new_marked_panel(test, 8, 8);

	drive_pixel_at(p, 1, 1, LEVEL_BLACK, 100, 3);
	p->b.mark[4 * 8 + 4] = 2;

	epdc_wb_pulse(&p->b, whole_panel(p), 7);
	epdc_wb_revert(&p->b, whole_panel(p), 7);

	KUNIT_EXPECT_EQ(test, p->b.mark[4 * 8 + 4], 2);
	expect_pixel_idle(test, p, 4, 4, LEVEL_WHITE);

	p->now = 700;
	merge_full(p, whole_panel(p), 8, 0);
	epdc_wb_revert(&p->b, whole_panel(p), 8);

	KUNIT_EXPECT_EQ(test, p->b.mark[1 * 8 + 1], epdc_dwell_stamp(100));
	expect_pixel_idle(test, p, 1, 1, LEVEL_BLACK);
}

static void reagl_halo_pays_one_owed_pulse_on_adjacent_white_pixel(struct kunit *test)
{
	struct wb_panel *p = new_marked_panel(test, 8, 8);
	u32 remaining = 0;

	p->b.mark[4 * 8 + 4] = 2;
	p->b.mark[4 * 8 + 5] = 1;
	set_target(p, 3, 4, GRAY_BLACK);
	set_target(p, 6, 4, GRAY_BLACK);

	merge_partial(p, whole_panel(p), 7, 0);
	epdc_wb_halo(&p->b, whole_panel(p), 7, BIT_ULL(7));
	settle_with_dwell(p, whole_panel(p), 7, 0, &remaining);

	KUNIT_EXPECT_EQ(test, p->b.mark[4 * 8 + 4], 1);
	KUNIT_EXPECT_EQ(test, p->b.mark[4 * 8 + 5], 0);
	KUNIT_EXPECT_EQ(test, remaining, 1);
}

static struct kunit_case epdc_wb_cases[] = {
	KUNIT_CASE(init_fills_working_buffer_and_shadow_with_vendor_white),
	KUNIT_CASE(partial_merge_drives_only_changed_pixels),
	KUNIT_CASE(full_merge_takes_all_free_pixels_and_skips_pixels_of_running_luts),
	KUNIT_CASE(settle_rests_only_finished_lut_pixels_and_keeps_other_luts_running),
	KUNIT_CASE(merge_clears_stale_transition_state_bits_on_taken_pixel),
	KUNIT_CASE(tiled_merge_larger_than_one_tile_takes_every_pixel_once),
	KUNIT_CASE(merge_and_halo_boxes_bound_only_the_pixels_actually_assigned),
	KUNIT_CASE(reagl_halo_marks_four_white_neighbours_with_table1_and_settles_them),
	KUNIT_CASE(reagl_halo_skips_neighbours_owned_by_another_running_lut),
	KUNIT_CASE(reagl_halo_in_full_update_cleans_white_neighbours_of_black_to_black),
	KUNIT_CASE(reagl_halo_crosses_own_rects_but_leaves_cleaning_lut_alone),
	KUNIT_CASE(revert_restores_merged_and_halo_pixels_without_touching_other_luts),
	KUNIT_CASE(pixel_returning_to_white_after_long_black_dwell_owes_pulses),
	KUNIT_CASE(driving_pixel_black_again_clears_debt_and_brief_dwell_owes_nothing),
	KUNIT_CASE(settling_without_dose_leaves_no_debt_after_long_dwell),
	KUNIT_CASE(pixel_coming_to_white_from_gray_owes_no_pulses),
	KUNIT_CASE(full_update_driving_black_to_black_resets_dwell_clock),
	KUNIT_CASE(medium_dwell_over_8x8_area_distributes_exact_share_of_pulses),
	KUNIT_CASE(pulse_drives_only_idle_white_pixels_with_debt_and_counts_down),
	KUNIT_CASE(cleaning_flash_adds_its_share_to_black_pixels_even_after_brief_dwell),
	KUNIT_CASE(cleaning_flash_adds_on_top_of_long_dwell_share),
	KUNIT_CASE(periodic_keep_holds_black_stamps_old_and_leaves_white_debts_alone),
	KUNIT_CASE(keep_after_long_sleep_marks_wrapped_black_stamps_as_old),
	KUNIT_CASE(panel_without_mark_array_records_no_debts_and_pulses_nothing),
	KUNIT_CASE(revert_preserves_pulse_debt_and_black_dwell_stamp),
	KUNIT_CASE(reagl_halo_pays_one_owed_pulse_on_adjacent_white_pixel),
	{}
};

static struct kunit_suite epdc_wb_suite = {
	.name = "libra-epdc-wb",
	.test_cases = epdc_wb_cases,
};

kunit_test_suite(epdc_wb_suite);

MODULE_DESCRIPTION("KUnit tests of the libra-epdc working buffer");
MODULE_LICENSE("GPL");
MODULE_IMPORT_NS("EXPORTED_FOR_KUNIT_TESTING");
