// SPDX-License-Identifier: GPL-2.0
/*
 * Copyright (C) 2026 Kuersat Akmaz
 *
 * KUnit tests of epdc_compose: planes into the target image and the content map.
 */
#include <drm/drm_blend.h>
#include <drm/drm_rect.h>
#include <kunit/test.h>
#include <uapi/drm/drm_mode.h>

#include "../epdc_compose.h"
#include "../uapi/libra_epdc.h"

#define PANEL_W		8
#define PANEL_H		8
#define UNPAINTED	0xee

struct canvas {
	u8 target[PANEL_W * PANEL_H];
	u8 content[PANEL_W * PANEL_H];
};

struct plane_spec {
	const u8 *pixels;
	u32 fb_w, fb_h;
	struct drm_rect src_rect;	/* empty: whole framebuffer */
	int dst_x, dst_y;
	unsigned int rotation;		/* 0: DRM_MODE_ROTATE_0 */
	u8 content;			/* default: LIBRA_EPDC_CONTENT_GRAPHICS */
};

static struct canvas *new_canvas(struct kunit *test, u8 background)
{
	struct canvas *c = kunit_kzalloc(test, sizeof(*c), GFP_KERNEL);

	KUNIT_ASSERT_NOT_NULL(test, c);
	memset(c->target, background, sizeof(c->target));
	memset(c->content, UNPAINTED, sizeof(c->content));
	return c;
}

static u8 *filled_fb(struct kunit *test, u32 w, u32 h, u8 gray)
{
	u8 *fb = kunit_kzalloc(test, w * h, GFP_KERNEL);

	KUNIT_ASSERT_NOT_NULL(test, fb);
	memset(fb, gray, w * h);
	return fb;
}

static u8 *numbered_fb(struct kunit *test, u32 w, u32 h)
{
	u8 *fb = kunit_kzalloc(test, w * h, GFP_KERNEL);
	u32 i;

	KUNIT_ASSERT_NOT_NULL(test, fb);
	for (i = 0; i < w * h; i++)
		fb[i] = 1 + i;
	return fb;
}

static struct epdc_plane make_plane(struct plane_spec s)
{
	unsigned int rot = s.rotation ? s.rotation : DRM_MODE_ROTATE_0;
	bool turned = rot & (DRM_MODE_ROTATE_90 | DRM_MODE_ROTATE_270);
	struct drm_rect src = drm_rect_visible(&s.src_rect) ?
			      s.src_rect : DRM_RECT_INIT(0, 0, s.fb_w, s.fb_h);
	int sw = drm_rect_width(&src);
	int sh = drm_rect_height(&src);

	return (struct epdc_plane){
		.src = { .pixels = s.pixels, .pitch = s.fb_w, .width = s.fb_w, .height = s.fb_h },
		.src_rect = src,
		.dst = DRM_RECT_INIT(s.dst_x, s.dst_y, turned ? sh : sw, turned ? sw : sh),
		.rotation = rot,
		.content = s.content,
	};
}

static void compose_whole(struct canvas *c, const struct epdc_plane *planes, u32 count)
{
	epdc_compose(c->target, c->content, PANEL_W, PANEL_H, planes, count,
		     DRM_RECT_INIT(0, 0, PANEL_W, PANEL_H));
}

static void expect_pixel(struct kunit *test, const struct canvas *c, u32 x, u32 y, u8 expected)
{
	u8 actual = c->target[y * PANEL_W + x];

	KUNIT_EXPECT_EQ_MSG(test, actual, expected,
			    "pixel (%u,%u): expected gray 0x%02x, got 0x%02x",
			    x, y, expected, actual);
}

static void expect_content(struct kunit *test, const struct canvas *c, u32 x, u32 y, u8 expected)
{
	u8 actual = c->content[y * PANEL_W + x];

	KUNIT_EXPECT_EQ_MSG(test, actual, expected,
			    "pixel (%u,%u): expected content %u, got %u",
			    x, y, expected, actual);
}

static void every_rotation_matches_drm_rect_rotate(struct kunit *test)
{
	static const unsigned int rotations[] = {
		DRM_MODE_ROTATE_0, DRM_MODE_ROTATE_90, DRM_MODE_ROTATE_180, DRM_MODE_ROTATE_270,
	};
	const u32 fb_w = 5, fb_h = 3;
	const int dst_x = 1, dst_y = 2;
	u8 *fb = numbered_fb(test, fb_w, fb_h);
	u32 k, x, y;

	for (k = 0; k < ARRAY_SIZE(rotations); k++) {
		struct canvas *c = new_canvas(test, 0);
		struct epdc_plane plane = make_plane((struct plane_spec){
			.pixels = fb, .fb_w = fb_w, .fb_h = fb_h,
			.dst_x = dst_x, .dst_y = dst_y, .rotation = rotations[k],
		});

		compose_whole(c, &plane, 1);

		for (y = 0; y < fb_h; y++)
			for (x = 0; x < fb_w; x++) {
				struct drm_rect pos = DRM_RECT_INIT(x, y, 1, 1);

				drm_rect_rotate(&pos, fb_w, fb_h, rotations[k]);
				expect_pixel(test, c, dst_x + pos.x1, dst_y + pos.y1,
					     fb[y * fb_w + x]);
			}
	}
}

static void upright_libra_rotates_portrait_buffer_by_270_onto_landscape_panel(struct kunit *test)
{
	const u32 portrait_w = 3, portrait_h = 5;
	u8 *portrait = numbered_fb(test, portrait_w, portrait_h);
	struct canvas *c = new_canvas(test, 0);
	struct epdc_plane plane = make_plane((struct plane_spec){
		.pixels = portrait, .fb_w = portrait_w, .fb_h = portrait_h,
		.rotation = DRM_MODE_ROTATE_270,
	});

	compose_whole(c, &plane, 1);

	expect_pixel(test, c, 4, 0, portrait[0]);
	expect_pixel(test, c, 0, 0, portrait[4 * portrait_w + 0]);
	expect_pixel(test, c, 4, 2, portrait[0 * portrait_w + 2]);
	expect_pixel(test, c, 0, 2, portrait[4 * portrait_w + 2]);
}

static void topmost_plane_wins_in_both_image_and_content_map(struct kunit *test)
{
	u8 *white_bg = filled_fb(test, PANEL_W, PANEL_H, 0xff);
	u8 *dark_cover = filled_fb(test, 2, 2, 0x40);
	struct canvas *c = new_canvas(test, 0);
	struct epdc_plane planes[2] = {
		make_plane((struct plane_spec){
			.pixels = white_bg, .fb_w = PANEL_W, .fb_h = PANEL_H,
			.content = LIBRA_EPDC_CONTENT_GRAPHICS,
		}),
		make_plane((struct plane_spec){
			.pixels = dark_cover, .fb_w = 2, .fb_h = 2,
			.dst_x = 1, .dst_y = 1, .content = LIBRA_EPDC_CONTENT_PHOTO,
		}),
	};

	compose_whole(c, planes, 2);

	expect_pixel(test, c, 1, 1, 0x40);
	expect_pixel(test, c, 2, 2, 0x40);
	expect_content(test, c, 1, 1, LIBRA_EPDC_CONTENT_PHOTO);
	expect_pixel(test, c, 0, 0, 0xff);
	expect_pixel(test, c, 3, 3, 0xff);
	expect_content(test, c, 3, 3, LIBRA_EPDC_CONTENT_GRAPHICS);
}

static void compose_paints_only_inside_requested_area_and_plane_bounds(struct kunit *test)
{
	u8 *black = filled_fb(test, 4, 4, 0x00);
	struct canvas *c = new_canvas(test, 0x80);
	struct epdc_plane plane = make_plane((struct plane_spec){
		.pixels = black, .fb_w = 4, .fb_h = 4, .content = LIBRA_EPDC_CONTENT_MOTION,
	});
	struct drm_rect partial_area = DRM_RECT_INIT(2, 2, 4, 4);

	epdc_compose(c->target, c->content, PANEL_W, PANEL_H, &plane, 1, partial_area);

	expect_pixel(test, c, 2, 2, 0x00);
	expect_content(test, c, 2, 2, LIBRA_EPDC_CONTENT_MOTION);
	expect_pixel(test, c, 1, 1, 0x80);
	expect_pixel(test, c, 5, 5, 0x80);
	expect_content(test, c, 5, 5, UNPAINTED);
}

static void compose_accepts_null_content_map_and_paints_target_only(struct kunit *test)
{
	u8 *black = filled_fb(test, 4, 4, 0x00);
	struct canvas *c = new_canvas(test, 0x80);
	struct epdc_plane plane = make_plane((struct plane_spec){
		.pixels = black, .fb_w = 4, .fb_h = 4, .content = LIBRA_EPDC_CONTENT_PHOTO,
	});

	epdc_compose(c->target, NULL, PANEL_W, PANEL_H, &plane, 1,
		     DRM_RECT_INIT(0, 0, PANEL_W, PANEL_H));

	expect_pixel(test, c, 3, 3, 0x00);
	expect_pixel(test, c, 5, 5, 0x80);
}

static void subrect_of_framebuffer_is_painted_at_plane_destination(struct kunit *test)
{
	const u32 fb_w = 6, fb_h = 6;
	u8 *fb = numbered_fb(test, fb_w, fb_h);
	struct canvas *c = new_canvas(test, 0);
	struct epdc_plane plane = make_plane((struct plane_spec){
		.pixels = fb, .fb_w = fb_w, .fb_h = fb_h,
		.src_rect = DRM_RECT_INIT(2, 3, 2, 2),
		.dst_x = 5, .dst_y = 6,
	});

	compose_whole(c, &plane, 1);

	expect_pixel(test, c, 5, 6, fb[3 * fb_w + 2]);
	expect_pixel(test, c, 6, 7, fb[4 * fb_w + 3]);
	expect_pixel(test, c, 0, 0, 0);
}

static void damage_clip_lands_on_same_panel_pixel_as_compose_for_all_rotations(struct kunit *test)
{
	static const unsigned int rotations[] = {
		DRM_MODE_ROTATE_0, DRM_MODE_ROTATE_90, DRM_MODE_ROTATE_180, DRM_MODE_ROTATE_270,
	};
	const u32 fb_w = 5, fb_h = 3;
	u8 *fb = numbered_fb(test, fb_w, fb_h);
	u32 k, x, y;

	for (k = 0; k < ARRAY_SIZE(rotations); k++) {
		struct canvas *c = new_canvas(test, 0);
		struct epdc_plane plane = make_plane((struct plane_spec){
			.pixels = fb, .fb_w = fb_w, .fb_h = fb_h,
			.dst_x = 1, .dst_y = 2, .rotation = rotations[k],
		});

		compose_whole(c, &plane, 1);

		for (y = 0; y < fb_h; y++)
			for (x = 0; x < fb_w; x++) {
				struct drm_rect src_px = DRM_RECT_INIT(x, y, 1, 1);
				struct drm_rect dmg = epdc_compose_damage(&plane, src_px);

				KUNIT_ASSERT_EQ(test, drm_rect_width(&dmg), 1);
				KUNIT_ASSERT_EQ(test, drm_rect_height(&dmg), 1);
				expect_pixel(test, c, dmg.x1, dmg.y1, fb[y * fb_w + x]);
			}
	}
}

static void damage_clip_is_clipped_to_plane_source_and_empty_outside_it(struct kunit *test)
{
	u8 *fb = numbered_fb(test, 5, 3);
	struct epdc_plane plane = make_plane((struct plane_spec){
		.pixels = fb, .fb_w = 5, .fb_h = 3,
		.src_rect = DRM_RECT_INIT(1, 0, 2, 3),
		.dst_x = 1, .dst_y = 2,
	});
	struct drm_rect outside_clip = DRM_RECT_INIT(4, 0, 1, 1);
	struct drm_rect crossing_edge_clip = DRM_RECT_INIT(0, 0, 3, 1);
	struct drm_rect outside_result, edge_result;

	outside_result = epdc_compose_damage(&plane, outside_clip);
	edge_result = epdc_compose_damage(&plane, crossing_edge_clip);

	KUNIT_EXPECT_FALSE(test, drm_rect_visible(&outside_result));
	KUNIT_EXPECT_EQ(test, edge_result.x1, 1);
	KUNIT_EXPECT_EQ(test, edge_result.x2, 3);
	KUNIT_EXPECT_EQ(test, edge_result.y1, 2);
	KUNIT_EXPECT_EQ(test, edge_result.y2, 3);
}

static void large_rotated_buffer_matches_drm_rect_rotate_across_tile_bounds(struct kunit *test)
{
	static const unsigned int rotations[] = {
		DRM_MODE_ROTATE_0, DRM_MODE_ROTATE_90, DRM_MODE_ROTATE_180, DRM_MODE_ROTATE_270,
	};
	const u32 fb_w = 40, fb_h = 36, big_w = 48, big_h = 48;
	const int dst_x = 2, dst_y = 3;
	u8 *fb = kunit_kzalloc(test, fb_w * fb_h, GFP_KERNEL);
	u8 *target = kunit_kzalloc(test, big_w * big_h, GFP_KERNEL);
	u8 *content = kunit_kzalloc(test, big_w * big_h, GFP_KERNEL);
	u32 k, x, y, mismatches;

	KUNIT_ASSERT_NOT_NULL(test, fb);
	KUNIT_ASSERT_NOT_NULL(test, target);
	KUNIT_ASSERT_NOT_NULL(test, content);
	for (y = 0; y < fb_h; y++)
		for (x = 0; x < fb_w; x++)
			fb[y * fb_w + x] = (u8)((y * 41 + x * 7 + 1) & 0xff);

	for (k = 0; k < ARRAY_SIZE(rotations); k++) {
		struct epdc_plane plane = make_plane((struct plane_spec){
			.pixels = fb, .fb_w = fb_w, .fb_h = fb_h,
			.dst_x = dst_x, .dst_y = dst_y,
			.rotation = rotations[k],
			.content = LIBRA_EPDC_CONTENT_PHOTO,
		});

		memset(target, 0, big_w * big_h);
		memset(content, UNPAINTED, big_w * big_h);
		epdc_compose(target, content, big_w, big_h, &plane, 1,
			     DRM_RECT_INIT(0, 0, big_w, big_h));

		mismatches = 0;
		for (y = 0; y < fb_h; y++)
			for (x = 0; x < fb_w; x++) {
				struct drm_rect pos = DRM_RECT_INIT(x, y, 1, 1);
				u32 idx;

				drm_rect_rotate(&pos, fb_w, fb_h, rotations[k]);
				idx = (dst_y + pos.y1) * big_w + dst_x + pos.x1;
				mismatches += target[idx] != fb[y * fb_w + x] ||
					      content[idx] != LIBRA_EPDC_CONTENT_PHOTO;
			}
		KUNIT_EXPECT_EQ_MSG(test, mismatches, 0,
				    "rotation 0x%x: %u pixel/content mismatches",
				    rotations[k], mismatches);
	}
}

static struct kunit_case epdc_compose_cases[] = {
	KUNIT_CASE(every_rotation_matches_drm_rect_rotate),
	KUNIT_CASE(upright_libra_rotates_portrait_buffer_by_270_onto_landscape_panel),
	KUNIT_CASE(topmost_plane_wins_in_both_image_and_content_map),
	KUNIT_CASE(compose_paints_only_inside_requested_area_and_plane_bounds),
	KUNIT_CASE(compose_accepts_null_content_map_and_paints_target_only),
	KUNIT_CASE(subrect_of_framebuffer_is_painted_at_plane_destination),
	KUNIT_CASE(damage_clip_lands_on_same_panel_pixel_as_compose_for_all_rotations),
	KUNIT_CASE(damage_clip_is_clipped_to_plane_source_and_empty_outside_it),
	KUNIT_CASE(large_rotated_buffer_matches_drm_rect_rotate_across_tile_bounds),
	{}
};

static struct kunit_suite epdc_compose_suite = {
	.name = "libra-epdc-compose",
	.test_cases = epdc_compose_cases,
};

kunit_test_suite(epdc_compose_suite);

MODULE_DESCRIPTION("KUnit tests of the libra-epdc composition");
MODULE_LICENSE("GPL");
MODULE_IMPORT_NS("EXPORTED_FOR_KUNIT_TESTING");
