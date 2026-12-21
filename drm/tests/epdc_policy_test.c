// SPDX-License-Identifier: GPL-2.0
/*
 * Copyright (C) 2026 Kuersat Akmaz
 *
 * KUnit tests of epdc_policy: choosing cleaning (GC16) and ordinary (GL16) updates per image.
 */
#include <kunit/test.h>
#include <linux/string.h>

#include "../epdc_policy.h"
#include "../epdc_wave.h"

struct scene {
	u8 *before, *target;
	u32 w, h;
	struct epdc_rect damage;
	struct epdc_rect photos[EPDC_POLICY_RECTS];
	u32 nphotos;
	struct epdc_policy policy;
	struct epdc_job job;
};

static struct epdc_rect rect(u32 x, u32 y, u32 w, u32 h)
{
	return (struct epdc_rect){ x, y, w, h };
}

static void fini_policy(void *p)
{
	epdc_policy_fini(p);
}

static struct scene *new_scene(struct kunit *test, u32 w, u32 h)
{
	struct scene *s = kunit_kzalloc(test, sizeof(*s), GFP_KERNEL);

	KUNIT_ASSERT_NOT_NULL(test, s);
	s->w = w;
	s->h = h;
	s->before = kunit_kmalloc(test, w * h, GFP_KERNEL);
	s->target = kunit_kmalloc(test, w * h, GFP_KERNEL);
	KUNIT_ASSERT_NOT_NULL(test, s->before);
	KUNIT_ASSERT_NOT_NULL(test, s->target);
	memset(s->before, 0xff, w * h);
	memset(s->target, 0xff, w * h);
	s->damage = rect(0, 0, w, h);
	KUNIT_ASSERT_EQ(test, epdc_policy_init(&s->policy, w, h), 0);
	KUNIT_ASSERT_EQ(test, kunit_add_action_or_reset(test, fini_policy, &s->policy), 0);
	return s;
}

static struct scene *libra_scene(struct kunit *test)
{
	return new_scene(test, 1264, 1680);
}

static void fill_rect(struct scene *s, u8 *img, struct epdc_rect r, u8 gray)
{
	u32 y;

	for (y = r.y; y < r.y + r.h; y++)
		memset(img + y * s->w + r.x, gray, r.w);
}

static void draw_gradient(struct scene *s, u8 *img, struct epdc_rect r)
{
	u32 x, y;

	for (y = r.y; y < r.y + r.h; y++)
		for (x = r.x; x < r.x + r.w; x++)
			img[y * s->w + x] = 176 + (y - r.y) / 8;
}

/* dark horizontal bands mimicking 30 px text lines separated by 30 px leading */
static void draw_text(struct scene *s, u8 *img, struct epdc_rect r, u32 seed)
{
	u32 x, y;

	for (y = r.y; y < r.y + r.h; y++) {
		if ((y - r.y) % 60 >= 30)
			continue;
		for (x = r.x; x < r.x + r.w; x++)
			if ((x * 7 + y * 3 + seed * 13) % 11 < 4)
				img[y * s->w + x] = seed * 37 % 200;
	}
}

static int run_plan(struct scene *s, bool stay)
{
	struct epdc_frame f = {
		.before = s->before, .target = s->target, .w = s->w, .h = s->h,
		.damage = &s->damage, .ndamage = 1,
		.photos = s->photos, .nphotos = s->nphotos,
		.stay = stay,
	};

	memset(&s->job, 0, sizeof(s->job));
	return epdc_policy_plan(&s->policy, &f, &s->job);
}

static int plan_image(struct scene *s)
{
	return run_plan(s, false);
}

static int plan_to_stay(struct scene *s)
{
	return run_plan(s, true);
}

static bool same_rect(struct epdc_rect a, struct epdc_rect b)
{
	return a.x == b.x && a.y == b.y && a.w == b.w && a.h == b.h;
}

static bool rect_encloses(struct epdc_rect outer, struct epdc_rect inner)
{
	return inner.x >= outer.x && inner.y >= outer.y &&
	       inner.x + inner.w <= outer.x + outer.w &&
	       inner.y + inner.h <= outer.y + outer.h;
}

static const struct epdc_part *cleaning_part(const struct scene *s)
{
	return s->job.nparts && s->job.part[0].mode == EPDC_WAVE_GC16 ? &s->job.part[0] : NULL;
}

static const struct epdc_part *ordinary_part(const struct scene *s)
{
	const struct epdc_part *last = s->job.nparts ? &s->job.part[s->job.nparts - 1] : NULL;

	return last && last->mode == EPDC_WAVE_GL16 ? last : NULL;
}

static void expect_cleans_exact(struct kunit *test, const struct scene *s,
				struct epdc_rect expected)
{
	const struct epdc_part *c = cleaning_part(s);

	KUNIT_ASSERT_NOT_NULL_MSG(test, c, "expected a cleaning part");
	KUNIT_ASSERT_EQ(test, c->want.n, 1);
	KUNIT_EXPECT_TRUE_MSG(test, same_rect(c->want.r[0], expected),
			      "expected cleaning (%u,%u %ux%u), got (%u,%u %ux%u)",
			      expected.x, expected.y, expected.w, expected.h,
			      c->want.r[0].x, c->want.r[0].y, c->want.r[0].w, c->want.r[0].h);
}

static void expect_ordinary_only(struct kunit *test, const struct scene *s)
{
	KUNIT_EXPECT_EQ(test, s->job.nparts, 1);
	KUNIT_EXPECT_NULL(test, cleaning_part(s));
	KUNIT_ASSERT_NOT_NULL(test, ordinary_part(s));
}

static void expect_ordinary_covers(struct kunit *test, const struct scene *s, u32 x, u32 y)
{
	const struct epdc_part *o = ordinary_part(s);

	KUNIT_ASSERT_NOT_NULL(test, o);
	KUNIT_EXPECT_TRUE_MSG(test, epdc_region_contains(&o->want, x, y),
			      "expected ordinary part to cover (%u,%u)", x, y);
}

static void expect_ordinary_excludes(struct kunit *test, const struct scene *s, u32 x, u32 y)
{
	const struct epdc_part *o = ordinary_part(s);

	KUNIT_ASSERT_NOT_NULL(test, o);
	KUNIT_EXPECT_FALSE_MSG(test, epdc_region_contains(&o->want, x, y),
			       "expected ordinary part to exclude (%u,%u)", x, y);
}

/* S31, S32: at most two parts, cleaning first, disjoint in-bounds rects, every changed pixel hit */
static void expect_sound_plan(struct kunit *test, const struct scene *s, int planned)
{
	const struct epdc_part *c = cleaning_part(s), *o = ordinary_part(s);
	u32 x, y, k, i, missed = 0;

	KUNIT_ASSERT_EQ(test, planned, 1);
	KUNIT_ASSERT_GE(test, s->job.nparts, 1);
	KUNIT_ASSERT_LE(test, s->job.nparts, EPDC_JOB_PARTS);
	KUNIT_EXPECT_EQ(test, s->job.nparts, (c ? 1 : 0) + (o ? 1 : 0));
	if (c) {
		KUNIT_EXPECT_TRUE(test, c->full);
		KUNIT_EXPECT_EQ(test, c->halo, 0);
	}
	if (o) {
		KUNIT_EXPECT_FALSE(test, o->full);
		KUNIT_EXPECT_EQ(test, o->halo, 1);
	}
	for (k = 0; k < s->job.nparts; k++) {
		const struct epdc_region *reg = &s->job.part[k].want;

		KUNIT_EXPECT_GT(test, reg->n, 0);
		for (i = 0; i < reg->n; i++) {
			KUNIT_EXPECT_FALSE(test, epdc_rect_empty(reg->r[i]));
			KUNIT_EXPECT_LE(test, reg->r[i].x + reg->r[i].w, s->w);
			KUNIT_EXPECT_LE(test, reg->r[i].y + reg->r[i].h, s->h);
			for (x = 0; x < i; x++)
				KUNIT_EXPECT_FALSE(test, epdc_rect_overlap(reg->r[i], reg->r[x]));
		}
	}
	for (y = 0; y < s->h; y++)
		for (x = 0; x < s->w; x++) {
			if (s->before[y * s->w + x] >> 4 == s->target[y * s->w + x] >> 4)
				continue;
			missed += !(c && epdc_region_contains(&c->want, x, y)) &&
				  !(o && epdc_region_contains(&o->want, x, y));
		}
	KUNIT_EXPECT_EQ(test, missed, 0);
}

static void rule_table_lists_only_picture_rule(struct kunit *test)
{
	KUNIT_EXPECT_STREQ(test, epdc_policy_rules[0].name, "picture");
	KUNIT_EXPECT_NULL(test, epdc_policy_rules[1].name);
	KUNIT_EXPECT_NULL(test, epdc_policy_rules[1].add);
}

static void identical_images_plan_no_update(struct kunit *test)
{
	struct scene *s = libra_scene(test);
	struct epdc_rect page = rect(64, 200, 1136, 1300);

	draw_text(s, s->before, page, 2);
	draw_text(s, s->target, page, 2);

	KUNIT_EXPECT_EQ(test, plan_image(s), 0);
}

static void stay_plans_full_panel_cleaning_even_when_unchanged(struct kunit *test)
{
	struct scene *s = libra_scene(test);
	struct epdc_rect whole = rect(0, 0, 1264, 1680);

	KUNIT_ASSERT_EQ(test, plan_to_stay(s), 1);
	KUNIT_EXPECT_EQ(test, s->job.nparts, 1);
	expect_cleans_exact(test, s, whole);

	draw_text(s, s->target, rect(64, 200, 100, 100), 2);
	KUNIT_ASSERT_EQ(test, plan_to_stay(s), 1);
	KUNIT_EXPECT_EQ(test, s->job.nparts, 1);
	expect_cleans_exact(test, s, whole);
}

/* S35: a flash leaves shadows after dark-to-light; ordinary + dwell compensation handles it */
static void large_dark_or_gray_area_turning_light_is_ordinary_not_cleaned(struct kunit *test)
{
	struct scene *black_scene = libra_scene(test);
	struct scene *gray_scene = libra_scene(test);
	int planned_black, planned_gray;

	fill_rect(black_scene, black_scene->before, rect(64, 192, 1136, 1312), 0);
	fill_rect(gray_scene, gray_scene->before, rect(0, 0, 1264, 1680), 160);
	fill_rect(gray_scene, gray_scene->target, rect(0, 0, 1264, 1680), 224);

	planned_black = plan_image(black_scene);
	planned_gray = plan_image(gray_scene);

	expect_sound_plan(test, black_scene, planned_black);
	expect_ordinary_only(test, black_scene);
	expect_sound_plan(test, gray_scene, planned_gray);
	expect_ordinary_only(test, gray_scene);
}

static void leaving_dark_picture_is_ordinary_not_cleaned(struct kunit *test)
{
	struct scene *s = libra_scene(test);
	struct epdc_rect cover = rect(64, 192, 640, 640);
	struct epdc_rect box = rect(720, 192, 32, 32);
	int planned;

	fill_rect(s, s->before, cover, 0);
	fill_rect(s, s->before, box, 0);

	planned = plan_image(s);

	expect_sound_plan(test, s, planned);
	expect_ordinary_only(test, s);
	expect_ordinary_covers(test, s, box.x, box.y);
	expect_ordinary_covers(test, s, cover.x, cover.y);
}

static void text_page_small_boxes_and_scattered_controls_are_ordinary(struct kunit *test)
{
	static const struct epdc_rect controls[] = {
		{ 640, 320, 320, 64 }, { 640, 704, 320, 64 }, { 640, 1088, 320, 64 },
	};
	struct scene *page = libra_scene(test);
	u32 i, gray;
	int planned;

	draw_text(page, page->before, rect(64, 200, 1136, 1300), 2);
	planned = plan_image(page);
	expect_sound_plan(test, page, planned);
	expect_ordinary_only(test, page);
	KUNIT_EXPECT_EQ(test, ordinary_part(page)->want.n, 1);

	for (gray = 0; gray <= 192; gray += 192) {
		struct scene *single_box = libra_scene(test);
		struct scene *three_controls = libra_scene(test);

		fill_rect(single_box, gray ? single_box->target : single_box->before,
			  rect(64, 200, 32, 32), gray);
		expect_sound_plan(test, single_box, plan_image(single_box));
		expect_ordinary_only(test, single_box);

		for (i = 0; i < ARRAY_SIZE(controls); i++)
			fill_rect(three_controls,
				  gray ? three_controls->target : three_controls->before,
				  controls[i], gray);
		expect_sound_plan(test, three_controls, plan_image(three_controls));
		expect_ordinary_only(test, three_controls);
	}
}

static void large_checkerboard_or_stripes_turning_white_are_ordinary(struct kunit *test)
{
	u32 pattern, x, y;

	for (pattern = 0; pattern < 2; pattern++) {
		struct scene *s = libra_scene(test);
		bool is_checker = pattern == 1;
		int planned;

		for (y = 128; y < 1520; y++)
			for (x = 64; x < 1200; x++)
				if (is_checker ? (x / 64 + y / 64) % 2 == 0 :
						 (y - 128) / 40 % 2 == 0)
					s->before[y * s->w + x] = 0;

		planned = plan_image(s);

		expect_sound_plan(test, s, planned);
		expect_ordinary_only(test, s);
	}
}

static void appearing_picture_cleans_exact_rect_while_distant_stays_ordinary(struct kunit *test)
{
	struct scene *s = libra_scene(test);
	struct epdc_rect cover = rect(64, 176, 240, 352);
	struct epdc_rect distant = rect(1120, 208, 96, 96);
	int planned;

	draw_text(s, s->before, cover, 0);
	draw_gradient(s, s->target, cover);
	fill_rect(s, s->before, distant, 0);
	s->photos[0] = cover;
	s->nphotos = 1;

	planned = plan_image(s);

	expect_sound_plan(test, s, planned);
	expect_cleans_exact(test, s, cover);
	expect_ordinary_covers(test, s, distant.x, distant.y);
	expect_ordinary_excludes(test, s, cover.x, cover.y);
}

static void leaving_picture_is_ordinary_alongside_distant_change(struct kunit *test)
{
	struct scene *s = libra_scene(test);
	struct epdc_rect cover = rect(64, 176, 240, 352);
	struct epdc_rect distant = rect(1120, 208, 96, 96);
	int planned;

	draw_gradient(s, s->before, cover);
	fill_rect(s, s->before, distant, 0);

	planned = plan_image(s);

	expect_sound_plan(test, s, planned);
	expect_ordinary_only(test, s);
	expect_ordinary_covers(test, s, distant.x, distant.y);
	expect_ordinary_covers(test, s, cover.x, cover.y);
}

/* S31: ordinary band is kept whole over the cover rather than split into many updates */
static void cover_inside_changing_text_band_produces_one_cleaning_and_one_band(struct kunit *test)
{
	struct scene *s = libra_scene(test);
	struct epdc_rect cover = rect(800, 400, 320, 400);
	struct epdc_rect text_band = rect(64, 300, 1136, 600);
	u32 x, y;
	int planned;

	draw_text(s, s->before, text_band, 1);
	draw_text(s, s->target, text_band, 2);
	for (y = cover.y; y < cover.y + cover.h; y++)
		for (x = cover.x; x < cover.x + cover.w; x++)
			s->target[y * s->w + x] = 96 + (x - cover.x) / 4;
	s->photos[0] = cover;
	s->nphotos = 1;

	planned = plan_image(s);

	expect_sound_plan(test, s, planned);
	KUNIT_EXPECT_EQ(test, s->job.nparts, 2);
	expect_cleans_exact(test, s, cover);
	KUNIT_ASSERT_NOT_NULL(test, ordinary_part(s));
	KUNIT_EXPECT_EQ(test, ordinary_part(s)->want.n, 1);
	KUNIT_EXPECT_TRUE(test, rect_encloses(ordinary_part(s)->want.r[0],
					      rect(64, 300, 1136, 570)));
	KUNIT_EXPECT_TRUE(test, rect_encloses(ordinary_part(s)->want.r[0], cover));
}

static void sub_level_change_inside_picture_plans_no_update(struct kunit *test)
{
	struct scene *s = libra_scene(test);
	struct epdc_rect cover = rect(64, 176, 240, 352);

	fill_rect(s, s->before, cover, 192);
	fill_rect(s, s->target, cover, 193);
	s->photos[0] = cover;
	s->nphotos = 1;

	KUNIT_EXPECT_EQ(test, plan_image(s), 0);
}

static void unaligned_picture_cleans_on_appear_and_stays_ordinary_on_leave(struct kunit *test)
{
	struct epdc_rect unaligned_cover = rect(13, 41, 22, 31);
	struct scene *appearing = new_scene(test, 160, 240);
	struct scene *leaving = new_scene(test, 160, 240);

	fill_rect(appearing, appearing->before, unaligned_cover, 192);
	fill_rect(appearing, appearing->target, unaligned_cover, 192);
	appearing->target[49 * 160 + 18] = 160;
	appearing->target[220 * 160 + 144] = 0;
	appearing->photos[0] = unaligned_cover;
	appearing->nphotos = 1;

	expect_sound_plan(test, appearing, plan_image(appearing));
	expect_cleans_exact(test, appearing, unaligned_cover);
	expect_ordinary_covers(test, appearing, 144, 220);

	fill_rect(leaving, leaving->before, unaligned_cover, 192);
	fill_rect(leaving, leaving->target, unaligned_cover, 192);
	leaving->target[49 * 160 + 18] = 160;
	leaving->target[220 * 160 + 144] = 0;

	expect_sound_plan(test, leaving, plan_image(leaving));
	expect_ordinary_only(test, leaving);
	expect_ordinary_covers(test, leaving, 18, 49);
	expect_ordinary_covers(test, leaving, 144, 220);
}

static void change_in_shared_cell_beside_picture_does_not_clean_picture(struct kunit *test)
{
	struct scene *s = new_scene(test, 160, 240);
	struct epdc_rect left_photo = rect(16, 32, 40, 48);
	struct epdc_rect right_photo = rect(80, 32, 48, 48);

	fill_rect(s, s->before, left_photo, 192);
	fill_rect(s, s->target, left_photo, 192);
	fill_rect(s, s->before, right_photo, 96);
	fill_rect(s, s->target, right_photo, 96);
	s->photos[0] = left_photo;
	s->photos[1] = right_photo;
	s->nphotos = 2;

	/* x = 60 lies outside left_photo (ends at 56) but shares its 16 px cell */
	s->target[40 * 160 + 60] = 0;
	expect_sound_plan(test, s, plan_image(s));
	KUNIT_EXPECT_NULL(test, cleaning_part(s));

	s->target[40 * 160 + 81] = 0;
	expect_sound_plan(test, s, plan_image(s));
	expect_cleans_exact(test, s, right_photo);
}

static void overlapping_pictures_are_cleaned_as_disjoint_union(struct kunit *test)
{
	struct scene *s = new_scene(test, 160, 240);
	struct epdc_rect first = rect(10, 40, 30, 40);
	struct epdc_rect second = rect(30, 60, 30, 40);
	u32 x, y, wrong = 0;
	int planned;

	s->photos[0] = first;
	s->photos[1] = second;
	s->nphotos = 2;
	s->target[65 * 160 + 35] = 192;

	planned = plan_image(s);

	expect_sound_plan(test, s, planned);
	KUNIT_ASSERT_NOT_NULL(test, cleaning_part(s));
	for (y = 0; y < 240; y++)
		for (x = 0; x < 160; x++)
			wrong += epdc_region_contains(&cleaning_part(s)->want, x, y) !=
				 (epdc_rect_contains(first, x, y) ||
				  epdc_rect_contains(second, x, y));
	KUNIT_EXPECT_EQ(test, wrong, 0);
}

static void distant_vertical_changes_become_separate_bands_in_one_ordinary_part(struct kunit *test)
{
	struct scene *s = libra_scene(test);
	const struct epdc_part *o;
	int planned;

	fill_rect(s, s->target, rect(100, 100, 50, 20), 0);
	fill_rect(s, s->target, rect(100, 1000, 50, 20), 0);

	planned = plan_image(s);

	expect_sound_plan(test, s, planned);
	expect_ordinary_only(test, s);
	o = ordinary_part(s);
	KUNIT_ASSERT_EQ(test, o->want.n, 2);
	KUNIT_EXPECT_TRUE(test, same_rect(o->want.r[0], rect(96, 96, 64, 32)));
	KUNIT_EXPECT_TRUE(test, same_rect(o->want.r[1], rect(96, 992, 64, 32)));
}

static void change_one_pixel_beside_picture_does_not_widen_cleaning(struct kunit *test)
{
	struct scene *s = new_scene(test, 160, 240);
	struct epdc_rect photo = rect(40, 40, 40, 40);
	int planned;

	s->photos[0] = photo;
	s->nphotos = 1;
	fill_rect(s, s->target, photo, 192);
	s->target[60 * 160 + 80] = 0;

	planned = plan_image(s);

	expect_sound_plan(test, s, planned);
	KUNIT_EXPECT_EQ(test, s->job.nparts, 2);
	expect_cleans_exact(test, s, photo);
	expect_ordinary_covers(test, s, 80, 60);
}

static void horizontally_adjacent_changes_merge_into_one_band(struct kunit *test)
{
	struct scene *s = new_scene(test, 160, 240);
	int planned;

	fill_rect(s, s->target, rect(10, 10, 20, 20), 0);
	fill_rect(s, s->target, rect(31, 10, 20, 20), 0);

	planned = plan_image(s);

	expect_sound_plan(test, s, planned);
	expect_ordinary_only(test, s);
	KUNIT_ASSERT_EQ(test, ordinary_part(s)->want.n, 1);
	KUNIT_EXPECT_TRUE(test, same_rect(ordinary_part(s)->want.r[0], rect(0, 0, 64, 32)));
}

static void changes_outside_damage_rect_are_ignored(struct kunit *test)
{
	struct scene *s = libra_scene(test);
	int planned;

	fill_rect(s, s->target, rect(100, 100, 50, 20), 0);
	fill_rect(s, s->target, rect(100, 1000, 50, 20), 0);
	s->damage = rect(0, 900, 1264, 200);

	planned = plan_image(s);

	KUNIT_ASSERT_EQ(test, planned, 1);
	expect_ordinary_only(test, s);
	KUNIT_ASSERT_EQ(test, ordinary_part(s)->want.n, 1);
	expect_ordinary_covers(test, s, 100, 1000);
	expect_ordinary_excludes(test, s, 100, 100);
}

static void max_pictures_over_changing_text_stay_two_updates(struct kunit *test)
{
	struct scene *s = libra_scene(test);
	struct epdc_rect text_area = rect(64, 200, 1136, 1000);
	const u32 num_photos = 17;
	u32 i;
	int planned;

	draw_text(s, s->before, text_area, 2);
	draw_text(s, s->target, text_area, 3);
	for (i = 0; i < num_photos; i++)
		s->photos[s->nphotos++] = rect(80 + i % 8 * 140, 220 + i / 8 * 240 + i % 8 * 15,
					       100, 100);

	planned = plan_image(s);

	expect_sound_plan(test, s, planned);
	KUNIT_EXPECT_EQ(test, s->job.nparts, 2);
	KUNIT_ASSERT_NOT_NULL(test, cleaning_part(s));
	KUNIT_EXPECT_EQ(test, cleaning_part(s)->want.n, num_photos);
	for (i = 0; i < cleaning_part(s)->want.n; i++) {
		KUNIT_EXPECT_EQ(test, cleaning_part(s)->want.r[i].w, 100);
		KUNIT_EXPECT_EQ(test, cleaning_part(s)->want.r[i].h, 100);
	}
	KUNIT_EXPECT_EQ(test, ordinary_part(s)->want.n, 1);
}

static void cleaning_region_overflow_falls_back_to_single_bounding_cleaning(struct kunit *test)
{
	struct scene *s = libra_scene(test);
	const u32 num_stripes = 17;
	u32 i;
	int planned;

	for (i = 0; i < num_stripes; i++) {
		struct epdc_rect across = rect(64, 100 + i * 80, 1100, 40);
		struct epdc_rect down = rect(80 + i * 64, 64, 32, 1500);

		fill_rect(s, s->target, across, 128);
		fill_rect(s, s->target, down, 64);
		s->photos[s->nphotos++] = i % 2 ? across : down;
	}

	planned = plan_image(s);

	expect_sound_plan(test, s, planned);
	KUNIT_EXPECT_EQ(test, s->job.nparts, 1);
	KUNIT_ASSERT_NOT_NULL(test, cleaning_part(s));
	KUNIT_EXPECT_EQ(test, cleaning_part(s)->want.n, 1);
}

static void ordinary_band_overflow_collapses_into_one_bounding_rect(struct kunit *test)
{
	struct scene *s = new_scene(test, 32, 70 * 160);
	u32 i;
	int planned;

	for (i = 0; i < 70; i++)
		s->target[i * 160 * 32] = 0;

	planned = plan_image(s);

	expect_sound_plan(test, s, planned);
	expect_ordinary_only(test, s);
	KUNIT_EXPECT_EQ(test, ordinary_part(s)->want.n, 1);
}

static struct kunit_case epdc_policy_test_cases[] = {
	KUNIT_CASE(rule_table_lists_only_picture_rule),
	KUNIT_CASE(identical_images_plan_no_update),
	KUNIT_CASE(stay_plans_full_panel_cleaning_even_when_unchanged),
	KUNIT_CASE(large_dark_or_gray_area_turning_light_is_ordinary_not_cleaned),
	KUNIT_CASE(leaving_dark_picture_is_ordinary_not_cleaned),
	KUNIT_CASE(text_page_small_boxes_and_scattered_controls_are_ordinary),
	KUNIT_CASE(large_checkerboard_or_stripes_turning_white_are_ordinary),
	KUNIT_CASE(appearing_picture_cleans_exact_rect_while_distant_stays_ordinary),
	KUNIT_CASE(leaving_picture_is_ordinary_alongside_distant_change),
	KUNIT_CASE(cover_inside_changing_text_band_produces_one_cleaning_and_one_band),
	KUNIT_CASE(sub_level_change_inside_picture_plans_no_update),
	KUNIT_CASE(unaligned_picture_cleans_on_appear_and_stays_ordinary_on_leave),
	KUNIT_CASE(change_in_shared_cell_beside_picture_does_not_clean_picture),
	KUNIT_CASE(overlapping_pictures_are_cleaned_as_disjoint_union),
	KUNIT_CASE(distant_vertical_changes_become_separate_bands_in_one_ordinary_part),
	KUNIT_CASE(change_one_pixel_beside_picture_does_not_widen_cleaning),
	KUNIT_CASE(horizontally_adjacent_changes_merge_into_one_band),
	KUNIT_CASE(changes_outside_damage_rect_are_ignored),
	KUNIT_CASE(max_pictures_over_changing_text_stay_two_updates),
	KUNIT_CASE(cleaning_region_overflow_falls_back_to_single_bounding_cleaning),
	KUNIT_CASE(ordinary_band_overflow_collapses_into_one_bounding_rect),
	{}
};

static struct kunit_suite epdc_policy_test_suite = {
	.name = "libra-epdc-policy",
	.test_cases = epdc_policy_test_cases,
};

kunit_test_suite(epdc_policy_test_suite);

MODULE_DESCRIPTION("KUnit tests of the libra-epdc update policy");
MODULE_LICENSE("GPL");
MODULE_IMPORT_NS("EXPORTED_FOR_KUNIT_TESTING");
