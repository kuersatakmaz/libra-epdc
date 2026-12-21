// SPDX-License-Identifier: GPL-2.0
/*
 * Copyright (C) 2026 Kuersat Akmaz
 *
 * KUnit tests of epdc_region: disjoint rectangles.
 */
#include <kunit/test.h>

#include "../epdc_region.h"

static struct epdc_rect rect(u32 x, u32 y, u32 w, u32 h)
{
	return (struct epdc_rect){ x, y, w, h };
}

static struct epdc_region *new_region(struct kunit *test)
{
	struct epdc_region *reg = kunit_kzalloc(test, sizeof(*reg), GFP_KERNEL);

	KUNIT_ASSERT_NOT_NULL(test, reg);
	return reg;
}

static void expect_disjoint(struct kunit *test, const struct epdc_region *reg)
{
	u32 i, j;

	for (i = 0; i < reg->n; i++) {
		KUNIT_EXPECT_FALSE(test, epdc_rect_empty(reg->r[i]));
		for (j = 0; j < i; j++)
			KUNIT_EXPECT_FALSE(test, epdc_rect_overlap(reg->r[i], reg->r[j]));
	}
}

static void expect_single_rect(struct kunit *test, const struct epdc_region *reg,
			       struct epdc_rect expected)
{
	KUNIT_ASSERT_EQ_MSG(test, reg->n, 1, "expected 1 rect in region, got %u", reg->n);
	KUNIT_EXPECT_EQ(test, reg->r[0].x, expected.x);
	KUNIT_EXPECT_EQ(test, reg->r[0].y, expected.y);
	KUNIT_EXPECT_EQ(test, reg->r[0].w, expected.w);
	KUNIT_EXPECT_EQ(test, reg->r[0].h, expected.h);
}

static void expect_exact_union(struct kunit *test, const struct epdc_region *reg,
			       struct epdc_rect first, struct epdc_rect second,
			       struct epdc_rect bounds)
{
	u32 x, y;

	for (y = bounds.y; y < bounds.y + bounds.h; y++)
		for (x = bounds.x; x < bounds.x + bounds.w; x++)
			KUNIT_EXPECT_EQ_MSG(test, epdc_region_contains(reg, x, y),
					    epdc_rect_contains(first, x, y) ||
					    epdc_rect_contains(second, x, y),
					    "pixel (%u,%u) mismatch", x, y);
}

static void expect_exact_difference(struct kunit *test, const struct epdc_region *reg,
				    struct epdc_rect base, struct epdc_rect removed,
				    struct epdc_rect bounds)
{
	u32 x, y;

	for (y = bounds.y; y < bounds.y + bounds.h; y++)
		for (x = bounds.x; x < bounds.x + bounds.w; x++)
			KUNIT_EXPECT_EQ_MSG(test, epdc_region_contains(reg, x, y),
					    epdc_rect_contains(base, x, y) &&
					    !epdc_rect_contains(removed, x, y),
					    "pixel (%u,%u) mismatch", x, y);
}

static void adding_overlapping_rects_keeps_every_pixel_once_and_disjoint(struct kunit *test)
{
	struct epdc_region *reg = new_region(test);
	struct epdc_rect first = rect(10, 40, 30, 40);
	struct epdc_rect overlapping = rect(30, 60, 30, 40);

	KUNIT_ASSERT_TRUE(test, epdc_region_add(reg, first));
	KUNIT_ASSERT_TRUE(test, epdc_region_add(reg, overlapping));

	expect_disjoint(test, reg);
	KUNIT_EXPECT_EQ(test, epdc_region_area(reg), 2200);
	expect_exact_union(test, reg, first, overlapping, rect(0, 30, 70, 80));
}

static void adding_covered_or_empty_rect_changes_nothing(struct kunit *test)
{
	struct epdc_region *reg = new_region(test);
	struct epdc_rect base = rect(10, 40, 30, 40);
	struct epdc_rect already_inside = rect(15, 45, 5, 5);
	struct epdc_rect empty = rect(0, 0, 0, 9);

	KUNIT_ASSERT_TRUE(test, epdc_region_add(reg, base));

	KUNIT_ASSERT_TRUE(test, epdc_region_add(reg, already_inside));
	KUNIT_ASSERT_TRUE(test, epdc_region_add(reg, empty));

	KUNIT_EXPECT_EQ(test, epdc_region_area(reg), 1200);
}

static void cutting_a_rect_removes_only_the_cut_pixels(struct kunit *test)
{
	struct epdc_region *reg = new_region(test);
	struct epdc_rect band = rect(0, 0, 100, 20);
	struct epdc_rect cover = rect(30, 5, 40, 30);

	KUNIT_ASSERT_TRUE(test, epdc_region_add(reg, band));

	KUNIT_ASSERT_TRUE(test, epdc_region_cut(reg, cover));

	expect_disjoint(test, reg);
	expect_exact_difference(test, reg, band, cover, rect(0, 0, 110, 40));
}

static void cutting_everything_leaves_an_empty_region(struct kunit *test)
{
	struct epdc_region *reg = new_region(test);

	KUNIT_ASSERT_TRUE(test, epdc_region_add(reg, rect(0, 0, 100, 20)));

	KUNIT_ASSERT_TRUE(test, epdc_region_cut(reg, rect(0, 0, 200, 200)));

	KUNIT_EXPECT_EQ(test, reg->n, 0);
}

static void cutting_past_capacity_returns_false_and_leaves_region_intact(struct kunit *test)
{
	struct epdc_region *reg = new_region(test);
	u32 i;

	for (i = 0; i < EPDC_REGION_MAX - 1; i++)
		KUNIT_ASSERT_TRUE(test, epdc_region_add(reg, rect(20 * i, 0, 10, 10)));
	KUNIT_ASSERT_TRUE(test, epdc_region_add(reg, rect(0, 20, 10, 10)));

	KUNIT_EXPECT_FALSE(test, epdc_region_cut(reg, rect(2, 22, 4, 4)));
	KUNIT_EXPECT_EQ(test, reg->n, EPDC_REGION_MAX);
	KUNIT_EXPECT_EQ(test, epdc_region_area(reg), EPDC_REGION_MAX * 100);
	KUNIT_EXPECT_TRUE(test, epdc_region_contains(reg, 4, 24));
}

static void adding_past_capacity_returns_false_and_keeps_region_intact(struct kunit *test)
{
	struct epdc_region *reg = new_region(test);
	u32 i;

	for (i = 0; i < EPDC_REGION_MAX; i++)
		KUNIT_ASSERT_TRUE(test, epdc_region_add(reg, rect(2 * i, 0, 1, 1)));

	KUNIT_EXPECT_FALSE(test, epdc_region_add(reg, rect(500, 0, 1, 1)));
	KUNIT_EXPECT_EQ(test, reg->n, EPDC_REGION_MAX);
}

static void cover_collapses_into_one_bounding_rect_when_full(struct kunit *test)
{
	struct epdc_region *reg = new_region(test);
	u32 i;

	epdc_region_cover(reg, rect(10, 10, 5, 5));
	for (i = 1; i < EPDC_REGION_MAX; i++)
		epdc_region_cover(reg, rect(2 * i, 0, 1, 1));

	epdc_region_cover(reg, rect(500, 30, 1, 1));

	expect_single_rect(test, reg, rect(2, 0, 499, 31));
}

static struct kunit_case epdc_region_cases[] = {
	KUNIT_CASE(adding_overlapping_rects_keeps_every_pixel_once_and_disjoint),
	KUNIT_CASE(adding_covered_or_empty_rect_changes_nothing),
	KUNIT_CASE(cutting_a_rect_removes_only_the_cut_pixels),
	KUNIT_CASE(cutting_everything_leaves_an_empty_region),
	KUNIT_CASE(cutting_past_capacity_returns_false_and_leaves_region_intact),
	KUNIT_CASE(adding_past_capacity_returns_false_and_keeps_region_intact),
	KUNIT_CASE(cover_collapses_into_one_bounding_rect_when_full),
	{}
};

static struct kunit_suite epdc_region_suite = {
	.name = "libra-epdc-region",
	.test_cases = epdc_region_cases,
};

kunit_test_suite(epdc_region_suite);

MODULE_DESCRIPTION("KUnit tests of the libra-epdc regions");
MODULE_LICENSE("GPL");
MODULE_IMPORT_NS("EXPORTED_FOR_KUNIT_TESTING");
