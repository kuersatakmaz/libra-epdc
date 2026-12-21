// SPDX-License-Identifier: GPL-2.0
/*
 * Copyright (C) 2026 Kuersat Akmaz
 *
 * KUnit tests of epdc_rect.
 */
#include <kunit/test.h>

#include "../epdc_rect.h"

static struct epdc_rect rect(u32 x, u32 y, u32 w, u32 h)
{
	return (struct epdc_rect){ x, y, w, h };
}

static void expect_rect(struct kunit *test, struct epdc_rect actual, struct epdc_rect expected)
{
	KUNIT_EXPECT_EQ_MSG(test, actual.x, expected.x,
			    "expected rect (%u,%u %ux%u), got (%u,%u %ux%u)",
			    expected.x, expected.y, expected.w, expected.h,
			    actual.x, actual.y, actual.w, actual.h);
	KUNIT_EXPECT_EQ_MSG(test, actual.y, expected.y,
			    "expected rect (%u,%u %ux%u), got (%u,%u %ux%u)",
			    expected.x, expected.y, expected.w, expected.h,
			    actual.x, actual.y, actual.w, actual.h);
	KUNIT_EXPECT_EQ_MSG(test, actual.w, expected.w,
			    "expected rect (%u,%u %ux%u), got (%u,%u %ux%u)",
			    expected.x, expected.y, expected.w, expected.h,
			    actual.x, actual.y, actual.w, actual.h);
	KUNIT_EXPECT_EQ_MSG(test, actual.h, expected.h,
			    "expected rect (%u,%u %ux%u), got (%u,%u %ux%u)",
			    expected.x, expected.y, expected.w, expected.h,
			    actual.x, actual.y, actual.w, actual.h);
}

static void overlapping_rects_share_pixels(struct kunit *test)
{
	struct epdc_rect left = rect(0, 0, 10, 10);
	struct epdc_rect shifted = rect(5, 5, 10, 10);

	KUNIT_EXPECT_TRUE(test, epdc_rect_overlap(left, shifted));
}

static void disjoint_or_touching_or_empty_rects_do_not_overlap(struct kunit *test)
{
	struct epdc_rect base = rect(0, 0, 10, 10);
	struct epdc_rect distant = rect(20, 0, 5, 5);
	struct epdc_rect touching_edge = rect(10, 0, 5, 5);
	struct epdc_rect empty_inside = rect(2, 2, 0, 3);

	KUNIT_EXPECT_FALSE(test, epdc_rect_overlap(base, distant));
	KUNIT_EXPECT_FALSE(test, epdc_rect_overlap(base, touching_edge));
	KUNIT_EXPECT_FALSE(test, epdc_rect_overlap(base, empty_inside));
}

static void union_encloses_both_rects_and_ignores_empty_ones(struct kunit *test)
{
	struct epdc_rect left = rect(0, 0, 10, 10);
	struct epdc_rect right = rect(20, 0, 5, 5);
	struct epdc_rect empty = rect(0, 0, 0, 0);

	expect_rect(test, epdc_rect_union(left, right), rect(0, 0, 25, 10));
	expect_rect(test, epdc_rect_union(empty, right), right);
}

static void intersect_returns_shared_area_or_empty_when_disjoint(struct kunit *test)
{
	struct epdc_rect left = rect(0, 0, 10, 10);
	struct epdc_rect shifted = rect(5, 5, 10, 10);
	struct epdc_rect distant = rect(20, 0, 5, 5);

	expect_rect(test, epdc_rect_intersect(left, shifted), rect(5, 5, 5, 5));
	KUNIT_EXPECT_TRUE(test, epdc_rect_empty(epdc_rect_intersect(left, distant)));
}

static void contains_includes_interior_and_excludes_far_edge(struct kunit *test)
{
	struct epdc_rect area = rect(0, 0, 10, 10);

	KUNIT_EXPECT_TRUE(test, epdc_rect_contains(area, 9, 9));
	KUNIT_EXPECT_FALSE(test, epdc_rect_contains(area, 10, 9));
}

static void grow_expands_by_margin_and_clips_to_panel_bounds(struct kunit *test)
{
	const u32 panel_w = 8, panel_h = 6, margin = 1;
	struct epdc_rect middle = rect(3, 2, 1, 1);
	struct epdc_rect top_left = rect(0, 0, 2, 1);
	struct epdc_rect bottom_right = rect(6, 4, 2, 2);

	expect_rect(test, epdc_rect_grow(middle, margin, panel_w, panel_h), rect(2, 1, 3, 3));
	expect_rect(test, epdc_rect_grow(top_left, margin, panel_w, panel_h), rect(0, 0, 3, 2));
	expect_rect(test, epdc_rect_grow(bottom_right, margin, panel_w, panel_h), rect(5, 3, 3, 3));
}

static struct kunit_case epdc_rect_cases[] = {
	KUNIT_CASE(overlapping_rects_share_pixels),
	KUNIT_CASE(disjoint_or_touching_or_empty_rects_do_not_overlap),
	KUNIT_CASE(union_encloses_both_rects_and_ignores_empty_ones),
	KUNIT_CASE(intersect_returns_shared_area_or_empty_when_disjoint),
	KUNIT_CASE(contains_includes_interior_and_excludes_far_edge),
	KUNIT_CASE(grow_expands_by_margin_and_clips_to_panel_bounds),
	{}
};

static struct kunit_suite epdc_rect_suite = {
	.name = "libra-epdc-rect",
	.test_cases = epdc_rect_cases,
};

kunit_test_suite(epdc_rect_suite);

MODULE_DESCRIPTION("KUnit tests of the libra-epdc rectangles");
MODULE_LICENSE("GPL");
