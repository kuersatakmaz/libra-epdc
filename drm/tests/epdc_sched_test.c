// SPDX-License-Identifier: GPL-2.0
/*
 * Copyright (C) 2026 Kuersat Akmaz
 *
 * KUnit tests of epdc_sched: the queue of panel updates and LUT slot allocation.
 */
#include <kunit/test.h>
#include <linux/bitops.h>
#include <linux/bits.h>
#include <linux/errno.h>
#include <linux/string.h>

#include "../epdc_sched.h"
#include "../epdc_wave.h"

struct sched_rig {
	struct epdc_sched sched;
	struct epdc_job started;		/* too large for the stack */
	u32 luts[EPDC_JOB_PARTS];
};

static struct epdc_rect rect(u32 x, u32 y, u32 w, u32 h)
{
	return (struct epdc_rect){ x, y, w, h };
}

static struct sched_rig *new_sched(struct kunit *test)
{
	struct sched_rig *r = kunit_kzalloc(test, sizeof(*r), GFP_KERNEL);

	KUNIT_ASSERT_NOT_NULL(test, r);
	epdc_sched_init(&r->sched);
	return r;
}

static struct epdc_job *ordinary_job(struct kunit *test, struct epdc_rect area)
{
	struct epdc_job *j = kunit_kzalloc(test, sizeof(*j), GFP_KERNEL);

	KUNIT_ASSERT_NOT_NULL(test, j);
	j->nparts = 1;
	j->temp = 7;
	j->part[0].mode = EPDC_WAVE_GL16;
	j->part[0].want.r[0] = area;
	j->part[0].want.n = 1;
	return j;
}

static struct epdc_job *cleaning_and_ordinary_job(struct kunit *test, struct epdc_rect clean_area,
						  struct epdc_rect ordinary_area)
{
	struct epdc_job *j = ordinary_job(test, ordinary_area);

	j->part[1] = j->part[0];
	j->part[0].mode = EPDC_WAVE_GC16;
	j->part[0].full = true;
	j->part[0].halo = 0;
	j->part[0].want.r[0] = clean_area;
	j->part[0].want.n = 1;
	j->nparts = 2;
	return j;
}

static struct epdc_job *clone_job(struct kunit *test, const struct epdc_job *src)
{
	struct epdc_job *copy = kunit_kzalloc(test, sizeof(*copy), GFP_KERNEL);

	KUNIT_ASSERT_NOT_NULL(test, copy);
	*copy = *src;
	return copy;
}

static bool start_next(struct sched_rig *r)
{
	return epdc_sched_next(&r->sched, &r->started, r->luts);
}

static void expect_started_last_rect(struct kunit *test, const struct sched_rig *r,
				     struct epdc_rect expected)
{
	struct epdc_rect actual = r->started.part[r->started.nparts - 1].want.r[0];

	KUNIT_EXPECT_EQ(test, actual.x, expected.x);
	KUNIT_EXPECT_EQ(test, actual.y, expected.y);
	KUNIT_EXPECT_EQ(test, actual.w, expected.w);
	KUNIT_EXPECT_EQ(test, actual.h, expected.h);
}

static void expect_running_luts(struct kunit *test, const struct sched_rig *r, u64 expected_mask)
{
	KUNIT_EXPECT_EQ_MSG(test, r->sched.luts, expected_mask,
			    "expected running LUT mask 0x%llx, got 0x%llx",
			    expected_mask, r->sched.luts);
}

static void empty_scheduler_is_idle_and_starts_nothing(struct kunit *test)
{
	struct sched_rig *r = new_sched(test);

	KUNIT_EXPECT_TRUE(test, epdc_sched_idle(&r->sched));
	KUNIT_EXPECT_FALSE(test, start_next(r));
	KUNIT_EXPECT_NULL(test, epdc_sched_done(&r->sched, 5));
	KUNIT_EXPECT_FALSE(test, epdc_sched_waits_in(&r->sched, rect(0, 0, 100, 100)));
}

static void overlapping_page_waits_while_disjoint_menu_runs_concurrently(struct kunit *test)
{
	struct sched_rig *r = new_sched(test);
	struct epdc_rect page2_area = rect(0, 0, 100, 100);
	struct epdc_rect page3_area = rect(1, 0, 90, 100);
	struct epdc_rect menu_area = rect(200, 0, 50, 50);
	struct epdc_job *page2 = ordinary_job(test, page2_area);
	struct epdc_job *page3 = ordinary_job(test, page3_area);
	struct epdc_job *menu = ordinary_job(test, menu_area);
	const struct epdc_part *finished;

	KUNIT_ASSERT_EQ(test, epdc_sched_add(&r->sched, page2), EPDC_SCHED_QUEUED);
	KUNIT_ASSERT_TRUE(test, start_next(r));
	KUNIT_EXPECT_EQ(test, r->luts[0], 1);
	expect_started_last_rect(test, r, page2_area);

	KUNIT_ASSERT_EQ(test, epdc_sched_add(&r->sched, page3), EPDC_SCHED_QUEUED);
	KUNIT_EXPECT_TRUE(test, epdc_sched_waits_in(&r->sched, rect(50, 50, 1, 1)));
	KUNIT_EXPECT_FALSE(test, epdc_sched_waits_in(&r->sched, menu_area));

	KUNIT_ASSERT_EQ(test, epdc_sched_add(&r->sched, menu), EPDC_SCHED_QUEUED);
	KUNIT_ASSERT_TRUE(test, start_next(r));
	KUNIT_EXPECT_EQ(test, r->luts[0], 2);
	expect_started_last_rect(test, r, menu_area);
	KUNIT_EXPECT_FALSE(test, start_next(r));

	finished = epdc_sched_done(&r->sched, 1);
	KUNIT_ASSERT_NOT_NULL(test, finished);
	KUNIT_EXPECT_EQ(test, finished->want.r[0].w, 100);
	KUNIT_EXPECT_NULL(test, epdc_sched_done(&r->sched, 1));

	KUNIT_ASSERT_TRUE(test, start_next(r));
	KUNIT_EXPECT_EQ(test, r->luts[0], 1);
	expect_started_last_rect(test, r, page3_area);
	KUNIT_EXPECT_FALSE(test, epdc_sched_idle(&r->sched));

	epdc_sched_done(&r->sched, 1);
	epdc_sched_done(&r->sched, 2);
	KUNIT_EXPECT_TRUE(test, epdc_sched_idle(&r->sched));
}

static void waiting_job_blocks_later_overlapping_job_even_when_luts_clear(struct kunit *test)
{
	struct sched_rig *r = new_sched(test);
	struct epdc_rect left_area = rect(0, 0, 10, 10);
	struct epdc_rect bridge_area = rect(5, 5, 50, 10);
	struct epdc_rect right_area = rect(50, 0, 10, 10);
	struct epdc_job *left = ordinary_job(test, left_area);
	struct epdc_job *bridge = ordinary_job(test, bridge_area);
	struct epdc_job *right = ordinary_job(test, right_area);

	epdc_sched_add(&r->sched, left);
	KUNIT_ASSERT_TRUE(test, start_next(r));
	epdc_sched_add(&r->sched, bridge);
	epdc_sched_add(&r->sched, right);

	KUNIT_EXPECT_FALSE(test, start_next(r));

	epdc_sched_done(&r->sched, 1);
	KUNIT_ASSERT_TRUE(test, start_next(r));
	expect_started_last_rect(test, r, bridge_area);
	KUNIT_EXPECT_FALSE(test, start_next(r));
}

static void touching_parts_meet_only_when_halo_reaches_across_the_edge(struct kunit *test)
{
	struct sched_rig *r = new_sched(test);
	struct epdc_job *left = ordinary_job(test, rect(0, 0, 10, 10));
	struct epdc_job *right_touching = ordinary_job(test, rect(10, 0, 10, 10));
	struct epdc_rect grown_at_origin, grown_interior;

	KUNIT_EXPECT_FALSE(test, epdc_part_meets(&left->part[0], &right_touching->part[0]));

	left->part[0].halo = 1;
	KUNIT_EXPECT_TRUE(test, epdc_part_meets(&left->part[0], &right_touching->part[0]));
	KUNIT_EXPECT_TRUE(test, epdc_part_meets(&right_touching->part[0], &left->part[0]));

	grown_at_origin = epdc_part_rect(&left->part[0], 0);
	KUNIT_EXPECT_EQ(test, grown_at_origin.x, 0);
	KUNIT_EXPECT_EQ(test, grown_at_origin.y, 0);
	KUNIT_EXPECT_EQ(test, grown_at_origin.w, 11);
	KUNIT_EXPECT_EQ(test, grown_at_origin.h, 11);

	right_touching->part[0].halo = 1;
	grown_interior = epdc_part_rect(&right_touching->part[0], 0);
	KUNIT_EXPECT_EQ(test, grown_interior.x, 9);
	KUNIT_EXPECT_EQ(test, grown_interior.w, 12);

	epdc_sched_add(&r->sched, left);
	epdc_sched_add(&r->sched, right_touching);
	KUNIT_ASSERT_TRUE(test, start_next(r));
	KUNIT_EXPECT_FALSE(test, start_next(r));
}

static void multi_rect_part_meets_through_any_of_its_rectangles(struct kunit *test)
{
	struct epdc_job *first = ordinary_job(test, rect(0, 0, 10, 10));
	struct epdc_job *scattered = ordinary_job(test, rect(500, 500, 10, 10));

	scattered->part[0].want.r[1] = rect(5, 5, 2, 2);
	scattered->part[0].want.n = 2;

	KUNIT_EXPECT_TRUE(test, epdc_part_meets(&scattered->part[0], &first->part[0]));
}

static void two_part_image_waits_as_a_whole_and_starts_both_parts_together(struct kunit *test)
{
	struct sched_rig *r = new_sched(test);
	struct epdc_job *running = ordinary_job(test, rect(0, 0, 100, 100));
	struct epdc_job *image = cleaning_and_ordinary_job(test, rect(300, 300, 40, 40),
							   rect(50, 50, 200, 200));
	const struct epdc_part *finished;

	epdc_sched_add(&r->sched, running);
	KUNIT_ASSERT_TRUE(test, start_next(r));
	epdc_sched_add(&r->sched, image);

	KUNIT_EXPECT_FALSE(test, start_next(r));
	KUNIT_EXPECT_EQ(test, hweight64(r->sched.luts), 1);
	KUNIT_EXPECT_TRUE(test, epdc_sched_waits_in(&r->sched, rect(310, 310, 1, 1)));

	epdc_sched_done(&r->sched, 1);
	KUNIT_ASSERT_TRUE(test, start_next(r));
	KUNIT_EXPECT_EQ(test, r->started.nparts, 2);
	KUNIT_EXPECT_EQ(test, r->luts[0], 1);
	KUNIT_EXPECT_EQ(test, r->luts[1], 2);
	expect_running_luts(test, r, BIT_ULL(1) | BIT_ULL(2));
	KUNIT_EXPECT_FALSE(test, epdc_sched_waits_in(&r->sched, rect(310, 310, 1, 1)));

	finished = epdc_sched_done(&r->sched, 2);
	KUNIT_ASSERT_NOT_NULL(test, finished);
	KUNIT_EXPECT_EQ(test, finished->mode, EPDC_WAVE_GL16);
	KUNIT_EXPECT_FALSE(test, epdc_sched_idle(&r->sched));

	finished = epdc_sched_done(&r->sched, 1);
	KUNIT_ASSERT_NOT_NULL(test, finished);
	KUNIT_EXPECT_EQ(test, finished->mode, EPDC_WAVE_GC16);
	KUNIT_EXPECT_TRUE(test, epdc_sched_idle(&r->sched));
}

static void overlapping_parts_of_the_same_image_start_together(struct kunit *test)
{
	struct sched_rig *r = new_sched(test);
	struct epdc_job *image = cleaning_and_ordinary_job(test, rect(50, 50, 40, 40),
							   rect(0, 0, 200, 200));

	epdc_sched_add(&r->sched, image);

	KUNIT_ASSERT_TRUE(test, start_next(r));
	expect_running_luts(test, r, BIT_ULL(1) | BIT_ULL(2));
}

static void identical_request_joins_only_the_last_overlapping_waiting_job(struct kunit *test)
{
	struct sched_rig *r = new_sched(test);
	struct epdc_job *base = ordinary_job(test, rect(0, 0, 10, 10));
	struct epdc_job *other_mode = clone_job(test, base);
	struct epdc_job *full_job = clone_job(test, base);
	struct epdc_job *other_temp = clone_job(test, base);
	struct epdc_job *with_halo = clone_job(test, other_temp);
	struct epdc_job *two_part = cleaning_and_ordinary_job(test, rect(0, 0, 5, 5),
							      rect(0, 0, 10, 10));

	other_mode->part[0].mode = EPDC_WAVE_GC16;
	full_job->part[0].full = true;
	other_temp->temp = 8;
	with_halo->part[0].halo = 1;
	two_part->temp = 8;
	two_part->part[1].halo = 1;

	KUNIT_EXPECT_EQ(test, epdc_sched_add(&r->sched, base), EPDC_SCHED_QUEUED);
	KUNIT_EXPECT_EQ(test, epdc_sched_add(&r->sched, base), EPDC_SCHED_JOINED);
	KUNIT_EXPECT_EQ(test, epdc_sched_add(&r->sched, other_mode), EPDC_SCHED_QUEUED);
	KUNIT_EXPECT_EQ(test, epdc_sched_add(&r->sched, base), EPDC_SCHED_QUEUED);
	KUNIT_EXPECT_EQ(test, epdc_sched_add(&r->sched, full_job), EPDC_SCHED_QUEUED);
	KUNIT_EXPECT_EQ(test, epdc_sched_add(&r->sched, other_temp), EPDC_SCHED_QUEUED);
	KUNIT_EXPECT_EQ(test, epdc_sched_add(&r->sched, with_halo), EPDC_SCHED_QUEUED);
	KUNIT_EXPECT_EQ(test, epdc_sched_add(&r->sched, two_part), EPDC_SCHED_QUEUED);
	KUNIT_EXPECT_EQ(test, epdc_sched_add(&r->sched, two_part), EPDC_SCHED_JOINED);
	KUNIT_EXPECT_EQ(test, r->sched.nwaiting, 7);
}

static void lut0_stays_reserved_and_two_part_job_waits_for_two_free_luts(struct kunit *test)
{
	struct sched_rig *r = new_sched(test);
	struct epdc_job *needs_two_luts;
	struct epdc_job *behind_needs_one_lut;
	u32 i;

	for (i = 0; i < 62; i++) {
		struct epdc_job *j = ordinary_job(test, rect(i * 4, 0, 1, 1));

		KUNIT_ASSERT_EQ(test, epdc_sched_add(&r->sched, j), EPDC_SCHED_QUEUED);
		KUNIT_ASSERT_TRUE(test, start_next(r));
		KUNIT_EXPECT_EQ(test, r->luts[0], i + 1);
	}

	needs_two_luts = cleaning_and_ordinary_job(test, rect(1000, 100, 1, 1),
						   rect(1000, 0, 1, 1));
	behind_needs_one_lut = ordinary_job(test, rect(1200, 0, 1, 1));
	epdc_sched_add(&r->sched, needs_two_luts);
	epdc_sched_add(&r->sched, behind_needs_one_lut);

	KUNIT_EXPECT_FALSE(test, start_next(r));

	KUNIT_ASSERT_NOT_NULL(test, epdc_sched_done(&r->sched, 17));
	KUNIT_ASSERT_TRUE(test, start_next(r));
	KUNIT_EXPECT_EQ(test, r->luts[0], 17);
	KUNIT_EXPECT_EQ(test, r->luts[1], 63);
	KUNIT_EXPECT_FALSE(test, start_next(r));
	KUNIT_EXPECT_EQ(test, r->sched.luts & BIT_ULL(0), 0);
}

static void queue_returns_enospc_when_full(struct kunit *test)
{
	struct sched_rig *r = new_sched(test);
	struct epdc_job *overflow_job = ordinary_job(test, rect(1600, 0, 1, 1));
	u32 i;

	for (i = 0; i < EPDC_SCHED_WAITING; i++) {
		struct epdc_job *j = ordinary_job(test, rect(1300 + i * 4, 0, 1, 1));

		KUNIT_ASSERT_EQ(test, epdc_sched_add(&r->sched, j), EPDC_SCHED_QUEUED);
	}

	KUNIT_EXPECT_EQ(test, epdc_sched_add(&r->sched, overflow_job), -ENOSPC);
}

static void requeue_frees_luts_and_puts_job_back_at_front_of_queue(struct kunit *test)
{
	struct sched_rig *r = new_sched(test);
	struct epdc_rect first_area = rect(0, 0, 100, 100);
	struct epdc_job *first = cleaning_and_ordinary_job(test, rect(20, 20, 10, 10), first_area);
	struct epdc_job *behind = ordinary_job(test, rect(50, 50, 100, 100));

	epdc_sched_add(&r->sched, first);
	epdc_sched_add(&r->sched, behind);
	KUNIT_ASSERT_TRUE(test, start_next(r));
	expect_running_luts(test, r, BIT_ULL(1) | BIT_ULL(2));

	epdc_sched_requeue(&r->sched, &r->started, r->luts);

	expect_running_luts(test, r, 0);
	KUNIT_EXPECT_EQ(test, r->sched.nwaiting, 2);
	KUNIT_EXPECT_FALSE(test, epdc_sched_idle(&r->sched));

	KUNIT_ASSERT_TRUE(test, start_next(r));
	KUNIT_EXPECT_EQ(test, r->started.nparts, 2);
	expect_started_last_rect(test, r, first_area);
	KUNIT_EXPECT_FALSE(test, start_next(r));
}

static struct kunit_case epdc_sched_cases[] = {
	KUNIT_CASE(empty_scheduler_is_idle_and_starts_nothing),
	KUNIT_CASE(overlapping_page_waits_while_disjoint_menu_runs_concurrently),
	KUNIT_CASE(waiting_job_blocks_later_overlapping_job_even_when_luts_clear),
	KUNIT_CASE(touching_parts_meet_only_when_halo_reaches_across_the_edge),
	KUNIT_CASE(multi_rect_part_meets_through_any_of_its_rectangles),
	KUNIT_CASE(two_part_image_waits_as_a_whole_and_starts_both_parts_together),
	KUNIT_CASE(overlapping_parts_of_the_same_image_start_together),
	KUNIT_CASE(identical_request_joins_only_the_last_overlapping_waiting_job),
	KUNIT_CASE(lut0_stays_reserved_and_two_part_job_waits_for_two_free_luts),
	KUNIT_CASE(queue_returns_enospc_when_full),
	KUNIT_CASE(requeue_frees_luts_and_puts_job_back_at_front_of_queue),
	{}
};

static struct kunit_suite epdc_sched_suite = {
	.name = "libra-epdc-sched",
	.test_cases = epdc_sched_cases,
};

kunit_test_suite(epdc_sched_suite);

MODULE_DESCRIPTION("KUnit tests of the libra-epdc update queue");
MODULE_LICENSE("GPL");
MODULE_IMPORT_NS("EXPORTED_FOR_KUNIT_TESTING");
