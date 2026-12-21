// SPDX-License-Identifier: GPL-2.0
/*
 * Copyright (C) 2026 Kuersat Akmaz
 *
 * KUnit tests of epdc_kms: DRM objects and what atomic commits hand to the screen (a fake here).
 */
#include <drm/drm_atomic.h>
#include <drm/drm_atomic_helper.h>
#include <drm/drm_atomic_uapi.h>
#include <drm/drm_blend.h>
#include <drm/drm_drv.h>
#include <drm/drm_fourcc.h>
#include <drm/drm_framebuffer.h>
#include <drm/drm_gem.h>
#include <drm/drm_gem_shmem_helper.h>
#include <drm/drm_kunit_helpers.h>
#include <drm/drm_mode_object.h>
#include <drm/drm_modeset_lock.h>
#include <drm/drm_property.h>
#include <kunit/test.h>
#include <linux/iosys-map.h>

#include "../epdc_kms.h"

#define PANEL_W		64
#define PANEL_H		48

struct kms_rig {
	struct drm_device drm;
	struct epdc_kms kms;
	u8 next[PANEL_W * PANEL_H];
	bool locked;
	u32 begins, shows;
	struct epdc_region damage;
	struct epdc_region photos;
	bool stay;
};

struct layer {
	struct drm_framebuffer *fb;
	int x, y;
	u32 sw, sh;			/* 0: framebuffer size */
	u32 cw, ch;			/* 0: source size, rotated */
	unsigned int rotation;		/* 0: DRM_MODE_ROTATE_0 */
	u64 content;
	const struct drm_mode_rect *clips;
	u32 nclips;
};

static struct epdc_rect rect(u32 x, u32 y, u32 w, u32 h)
{
	return (struct epdc_rect){ x, y, w, h };
}

static u8 *fake_begin(void *data)
{
	struct kms_rig *r = data;

	r->locked = true;
	r->begins++;
	return r->next;
}

static void fake_show(void *data, const struct epdc_show *s)
{
	struct kms_rig *r = data;
	u32 i;

	r->locked = false;
	r->shows++;
	epdc_region_clear(&r->damage);
	for (i = 0; i < s->ndamage; i++)
		epdc_region_cover(&r->damage, s->damage[i]);
	epdc_region_clear(&r->photos);
	for (i = 0; i < s->nphotos; i++)
		epdc_region_cover(&r->photos, s->photos[i]);
	r->stay = s->stay;
}

static const struct epdc_screen fake_screen = { .begin = fake_begin, .show = fake_show };

static void shutdown_drm(void *drm)
{
	drm_atomic_helper_shutdown(drm);
}

static struct kms_rig *new_kms_rig_for(struct kunit *test, const struct epdc_kms_panel *panel)
{
	struct device *dev = drm_kunit_helper_alloc_device(test);
	struct kms_rig *r;

	KUNIT_ASSERT_NOT_ERR_OR_NULL(test, dev);
	r = drm_kunit_helper_alloc_drm_device(test, dev, struct kms_rig, drm,
					      DRIVER_GEM | DRIVER_MODESET | DRIVER_ATOMIC);
	KUNIT_ASSERT_NOT_ERR_OR_NULL(test, r);
	memset(r->next, 0xaa, sizeof(r->next));
	KUNIT_ASSERT_EQ(test, epdc_kms_init(&r->kms, &r->drm, panel, &fake_screen, r), 0);
	KUNIT_ASSERT_EQ(test, kunit_add_action_or_reset(test, shutdown_drm, &r->drm), 0);
	return r;
}

static struct kms_rig *new_kms_rig(struct kunit *test)
{
	static const struct epdc_kms_panel default_panel = {
		.w = PANEL_W, .h = PANEL_H, .hz = 85,
		.width_mm = 142, .height_mm = 107,
		.orientation = DRM_MODE_PANEL_ORIENTATION_RIGHT_UP,
	};

	return new_kms_rig_for(test, &default_panel);
}

static void put_fb(void *fb)
{
	drm_framebuffer_put(fb);
}

static struct drm_framebuffer *new_fb(struct kunit *test, struct kms_rig *r, u32 format,
				      u32 w, u32 h, u8 gray)
{
	u32 cpp = format == DRM_FORMAT_R8 ? 1 : 4;
	struct drm_mode_fb_cmd2 cmd = {
		.width = w, .height = h, .pixel_format = format, .pitches = { w * cpp },
		.modifier = { DRM_FORMAT_MOD_LINEAR },
	};
	struct drm_gem_shmem_object *shmem = drm_gem_shmem_create(&r->drm, PAGE_ALIGN(w * h * cpp));
	struct drm_gem_object *obj;
	struct drm_framebuffer *fb;
	struct iosys_map map;
	u32 i;

	KUNIT_ASSERT_NOT_ERR_OR_NULL(test, shmem);
	obj = &shmem->base;
	KUNIT_ASSERT_EQ(test, drm_gem_vmap(obj, &map), 0);
	for (i = 0; i < w * h; i++)
		if (cpp == 1)
			((u8 *)map.vaddr)[i] = gray;
		else
			((u32 *)map.vaddr)[i] = gray << 16 | gray << 8 | gray;
	drm_gem_vunmap(obj, &map);
	fb = epdc_kms_fb_create(&r->drm, &cmd, &obj);
	KUNIT_ASSERT_NOT_ERR_OR_NULL(test, fb);
	KUNIT_ASSERT_EQ(test, kunit_add_action_or_reset(test, put_fb, fb), 0);
	return fb;
}

static struct drm_framebuffer *new_r8_fb(struct kunit *test, struct kms_rig *r, u32 w, u32 h,
					 u8 gray)
{
	return new_fb(test, r, DRM_FORMAT_R8, w, h, gray);
}

static struct drm_framebuffer *new_xrgb_fb(struct kunit *test, struct kms_rig *r, u32 w, u32 h,
					   u8 gray)
{
	return new_fb(test, r, DRM_FORMAT_XRGB8888, w, h, gray);
}

static void poke_r8(struct kunit *test, struct drm_framebuffer *fb, u32 x, u32 y, u8 gray)
{
	struct iosys_map map;

	KUNIT_ASSERT_EQ(test, drm_gem_vmap(fb->obj[0], &map), 0);
	((u8 *)map.vaddr)[y * fb->pitches[0] + x] = gray;
	drm_gem_vunmap(fb->obj[0], &map);
}

static void poke_xrgb(struct kunit *test, struct drm_framebuffer *fb, u32 x, u32 y, u32 xrgb)
{
	struct iosys_map map;

	KUNIT_ASSERT_EQ(test, drm_gem_vmap(fb->obj[0], &map), 0);
	((u32 *)map.vaddr)[y * fb->width + x] = xrgb;
	drm_gem_vunmap(fb->obj[0], &map);
}

static int run_commit(struct kunit *test, struct kms_rig *r, const struct layer *planes, u32 n,
		      const struct drm_display_mode *custom_mode, bool active, bool test_only)
{
	struct drm_modeset_acquire_ctx ctx;
	struct drm_atomic_commit *state;
	struct drm_connector_state *conn;
	struct drm_crtc_state *crtc;
	const struct drm_display_mode *mode = NULL;
	u32 i;
	int ret;

	if (active)
		mode = custom_mode ? custom_mode : &r->kms.mode;
	drm_modeset_acquire_init(&ctx, 0);
	state = drm_kunit_helper_atomic_state_alloc(test, &r->drm, &ctx);
	KUNIT_ASSERT_NOT_ERR_OR_NULL(test, state);
	conn = drm_atomic_get_connector_state(state, &r->kms.connector);
	KUNIT_ASSERT_NOT_ERR_OR_NULL(test, conn);
	KUNIT_ASSERT_EQ(test, drm_atomic_set_crtc_for_connector(conn, active ? &r->kms.crtc : NULL),
			0);
	crtc = drm_atomic_get_crtc_state(state, &r->kms.crtc);
	KUNIT_ASSERT_NOT_ERR_OR_NULL(test, crtc);
	KUNIT_ASSERT_EQ(test, drm_atomic_set_mode_for_crtc(crtc, mode), 0);
	crtc->enable = active;
	crtc->active = active;

	for (i = 0; i < EPDC_KMS_PLANES; i++) {
		struct drm_plane *plane = r->kms.planes[i];
		struct drm_plane_state *ps = drm_atomic_get_plane_state(state, plane);
		const struct layer *l = i < n && active ? &planes[i] : NULL;
		u32 sw, sh, cw, ch;
		bool turned;

		KUNIT_ASSERT_NOT_ERR_OR_NULL(test, ps);
		if (!l || !l->fb) {
			KUNIT_ASSERT_EQ(test, drm_atomic_set_crtc_for_plane(ps, NULL), 0);
			drm_atomic_set_fb_for_plane(ps, NULL);
			continue;
		}
		turned = l->rotation == DRM_MODE_ROTATE_90 || l->rotation == DRM_MODE_ROTATE_270;
		sw = l->sw ? l->sw : l->fb->width;
		sh = l->sh ? l->sh : l->fb->height;
		cw = l->cw ? l->cw : (turned ? sh : sw);
		ch = l->ch ? l->ch : (turned ? sw : sh);
		KUNIT_ASSERT_EQ(test, drm_atomic_set_crtc_for_plane(ps, &r->kms.crtc), 0);
		drm_atomic_set_fb_for_plane(ps, l->fb);
		ps->src_x = 0;
		ps->src_y = 0;
		ps->src_w = sw << 16;
		ps->src_h = sh << 16;
		ps->crtc_x = l->x;
		ps->crtc_y = l->y;
		ps->crtc_w = cw;
		ps->crtc_h = ch;
		ps->rotation = l->rotation ? l->rotation : DRM_MODE_ROTATE_0;
		KUNIT_ASSERT_EQ(test, plane->funcs->atomic_set_property(plane, ps, r->kms.content,
									l->content), 0);
		if (l->nclips) {
			size_t size = l->nclips * sizeof(*l->clips);
			struct drm_property_blob *b;

			b = drm_property_create_blob(&r->drm, size, l->clips);
			KUNIT_ASSERT_NOT_ERR_OR_NULL(test, b);
			drm_property_blob_put(ps->fb_damage_clips);
			ps->fb_damage_clips = b;
		}
	}

	ret = test_only ? drm_atomic_check_only(state) : drm_atomic_commit(state);
	KUNIT_ASSERT_NE(test, ret, -EDEADLK);
	drm_modeset_drop_locks(&ctx);
	drm_modeset_acquire_fini(&ctx);
	return ret;
}

static int commit_planes(struct kunit *test, struct kms_rig *r, const struct layer *planes, u32 n)
{
	return run_commit(test, r, planes, n, NULL, true, false);
}

static int commit_primary(struct kunit *test, struct kms_rig *r, const struct layer *primary)
{
	return commit_planes(test, r, primary, 1);
}

static int commit_overlay_only(struct kunit *test, struct kms_rig *r, u32 zpos,
			       const struct layer *l)
{
	struct drm_modeset_acquire_ctx ctx;
	struct drm_atomic_commit *state;
	struct drm_plane *plane = r->kms.planes[zpos];
	struct drm_plane_state *ps;
	u32 sw, sh, cw, ch;
	bool turned;
	int ret;

	drm_modeset_acquire_init(&ctx, 0);
	state = drm_kunit_helper_atomic_state_alloc(test, &r->drm, &ctx);
	KUNIT_ASSERT_NOT_ERR_OR_NULL(test, state);
	ps = drm_atomic_get_plane_state(state, plane);
	KUNIT_ASSERT_NOT_ERR_OR_NULL(test, ps);
	turned = l->rotation == DRM_MODE_ROTATE_90 || l->rotation == DRM_MODE_ROTATE_270;
	sw = l->sw ? l->sw : l->fb->width;
	sh = l->sh ? l->sh : l->fb->height;
	cw = l->cw ? l->cw : (turned ? sh : sw);
	ch = l->ch ? l->ch : (turned ? sw : sh);
	KUNIT_ASSERT_EQ(test, drm_atomic_set_crtc_for_plane(ps, &r->kms.crtc), 0);
	drm_atomic_set_fb_for_plane(ps, l->fb);
	ps->src_x = 0;
	ps->src_y = 0;
	ps->src_w = sw << 16;
	ps->src_h = sh << 16;
	ps->crtc_x = l->x;
	ps->crtc_y = l->y;
	ps->crtc_w = cw;
	ps->crtc_h = ch;
	ps->rotation = l->rotation ? l->rotation : DRM_MODE_ROTATE_0;
	KUNIT_ASSERT_EQ(test, plane->funcs->atomic_set_property(plane, ps, r->kms.content,
								l->content), 0);
	if (l->nclips) {
		size_t size = l->nclips * sizeof(*l->clips);
		struct drm_property_blob *b = drm_property_create_blob(&r->drm, size, l->clips);

		KUNIT_ASSERT_NOT_ERR_OR_NULL(test, b);
		drm_property_blob_put(ps->fb_damage_clips);
		ps->fb_damage_clips = b;
	}
	ret = drm_atomic_commit(state);
	KUNIT_ASSERT_NE(test, ret, -EDEADLK);
	drm_modeset_drop_locks(&ctx);
	drm_modeset_acquire_fini(&ctx);
	return ret;
}

static int commit_disable(struct kunit *test, struct kms_rig *r)
{
	return run_commit(test, r, NULL, 0, NULL, false, false);
}

static int check_planes(struct kunit *test, struct kms_rig *r, const struct layer *planes, u32 n)
{
	return run_commit(test, r, planes, n, NULL, true, true);
}

static int check_primary(struct kunit *test, struct kms_rig *r, const struct layer *primary)
{
	return check_planes(test, r, primary, 1);
}

static int check_mode(struct kunit *test, struct kms_rig *r, const struct drm_display_mode *mode,
		      const struct layer *primary)
{
	return run_commit(test, r, primary, 1, mode, true, true);
}

static struct drm_property *find_prop(struct drm_mode_object *obj, const char *name)
{
	u32 i;

	for (i = 0; i < obj->properties->count; i++)
		if (!strcmp(obj->properties->properties[i]->name, name))
			return obj->properties->properties[i];
	return NULL;
}

static void expect_pixel(struct kunit *test, const struct kms_rig *r, u32 x, u32 y, u8 expected)
{
	u8 actual = r->next[y * PANEL_W + x];

	KUNIT_EXPECT_EQ_MSG(test, actual, expected,
			    "pixel (%u,%u): expected 0x%02x, got 0x%02x", x, y, expected, actual);
}

static void expect_all_pixels(struct kunit *test, const struct kms_rig *r, u8 expected)
{
	u32 i;

	for (i = 0; i < PANEL_W * PANEL_H; i++)
		KUNIT_ASSERT_EQ(test, r->next[i], expected);
}

static void expect_damage_union(struct kunit *test, const struct kms_rig *r,
				struct epdc_rect first, struct epdc_rect second)
{
	u32 x, y;

	for (y = 0; y < PANEL_H; y++)
		for (x = 0; x < PANEL_W; x++)
			KUNIT_EXPECT_EQ_MSG(test, epdc_region_contains(&r->damage, x, y),
					    epdc_rect_contains(first, x, y) ||
					    epdc_rect_contains(second, x, y),
					    "damage mismatch at (%u,%u)", x, y);
}

static void expect_damage_exact(struct kunit *test, const struct kms_rig *r,
				struct epdc_rect expected)
{
	expect_damage_union(test, r, expected, rect(0, 0, 0, 0));
}

static void expect_single_photo(struct kunit *test, const struct kms_rig *r,
				struct epdc_rect expected)
{
	KUNIT_ASSERT_EQ(test, r->photos.n, 1);
	KUNIT_EXPECT_EQ(test, r->photos.r[0].x, expected.x);
	KUNIT_EXPECT_EQ(test, r->photos.r[0].y, expected.y);
	KUNIT_EXPECT_EQ(test, r->photos.r[0].w, expected.w);
	KUNIT_EXPECT_EQ(test, r->photos.r[0].h, expected.h);
}

static void expect_photo_pixel(struct kunit *test, const struct kms_rig *r, u32 x, u32 y,
			       bool expected_photo)
{
	KUNIT_EXPECT_EQ_MSG(test, epdc_region_contains(&r->photos, x, y), expected_photo,
			    "photo status mismatch at (%u,%u)", x, y);
}

static void kms_exposes_crtc_encoder_dpi_connector_mode_and_orientation(struct kunit *test)
{
	static const struct epdc_kms_panel panel = {
		.w = 64, .h = 48, .hz = 85,
		.width_mm = 142, .height_mm = 107,
		.orientation = DRM_MODE_PANEL_ORIENTATION_RIGHT_UP,
	};
	struct kms_rig *r = new_kms_rig_for(test, &panel);
	struct drm_display_mode *mode;

	KUNIT_EXPECT_EQ(test, r->drm.mode_config.num_crtc, 1);
	KUNIT_EXPECT_EQ(test, r->drm.mode_config.num_encoder, 1);
	KUNIT_EXPECT_EQ(test, r->drm.mode_config.num_connector, 1);
	KUNIT_EXPECT_EQ(test, r->kms.encoder.encoder_type, DRM_MODE_ENCODER_NONE);
	KUNIT_EXPECT_EQ(test, r->kms.connector.connector_type, DRM_MODE_CONNECTOR_DPI);

	mutex_lock(&r->drm.mode_config.mutex);
	KUNIT_EXPECT_EQ(test, r->kms.connector.funcs->fill_modes(&r->kms.connector, 4096, 4096), 1);
	mutex_unlock(&r->drm.mode_config.mutex);

	KUNIT_EXPECT_EQ(test, r->kms.connector.status, connector_status_connected);
	mode = list_first_entry(&r->kms.connector.modes, struct drm_display_mode, head);
	KUNIT_EXPECT_EQ(test, mode->hdisplay, 64);
	KUNIT_EXPECT_EQ(test, mode->vdisplay, 48);
	KUNIT_EXPECT_EQ(test, drm_mode_vrefresh(mode), 85);
	KUNIT_EXPECT_TRUE(test, mode->type & DRM_MODE_TYPE_PREFERRED);
	KUNIT_EXPECT_EQ(test, r->kms.connector.display_info.width_mm, 142);
	KUNIT_EXPECT_EQ(test, r->kms.connector.display_info.height_mm, 107);
	KUNIT_EXPECT_NOT_NULL(test, find_prop(&r->kms.connector.base, "panel orientation"));
	KUNIT_EXPECT_EQ(test, r->kms.connector.display_info.panel_orientation,
			DRM_MODE_PANEL_ORIENTATION_RIGHT_UP);
}

static void every_plane_has_expected_type_formats_immutable_zpos_and_epd_content(struct kunit *test)
{
	struct kms_rig *r = new_kms_rig(test);
	struct drm_property *content = r->kms.content;
	u32 i;

	KUNIT_EXPECT_EQ(test, r->drm.mode_config.num_total_plane, EPDC_KMS_PLANES);
	KUNIT_ASSERT_NOT_NULL(test, content);
	KUNIT_EXPECT_STREQ(test, content->name, LIBRA_EPDC_PROP_CONTENT);
	KUNIT_EXPECT_TRUE(test, content->flags & DRM_MODE_PROP_ENUM);
	KUNIT_ASSERT_EQ(test, content->num_values, 3);

	for (i = 0; i < EPDC_KMS_PLANES; i++) {
		struct drm_plane *p = r->kms.planes[i];
		struct drm_property *zpos = find_prop(&p->base, "zpos");
		u64 default_content;

		KUNIT_EXPECT_EQ(test, p->type, i ? DRM_PLANE_TYPE_OVERLAY : DRM_PLANE_TYPE_PRIMARY);
		KUNIT_EXPECT_EQ(test, p->possible_crtcs, 1);
		KUNIT_ASSERT_EQ(test, p->format_count, 2);
		KUNIT_EXPECT_EQ(test, p->format_types[0], DRM_FORMAT_R8);
		KUNIT_EXPECT_EQ(test, p->format_types[1], DRM_FORMAT_XRGB8888);
		KUNIT_EXPECT_TRUE(test,
				  drm_plane_has_format(p, DRM_FORMAT_R8, DRM_FORMAT_MOD_LINEAR));
		KUNIT_ASSERT_NOT_NULL(test, zpos);
		KUNIT_EXPECT_TRUE(test, zpos->flags & DRM_MODE_PROP_IMMUTABLE);
		KUNIT_EXPECT_EQ(test, p->state->zpos, i);
		KUNIT_EXPECT_NOT_NULL(test, p->rotation_property);
		KUNIT_EXPECT_NOT_NULL(test, find_prop(&p->base, "FB_DAMAGE_CLIPS"));
		KUNIT_EXPECT_NOT_NULL(test, find_prop(&p->base, LIBRA_EPDC_PROP_CONTENT));
		KUNIT_ASSERT_EQ(test,
				p->funcs->atomic_get_property(p, p->state, content,
							      &default_content), 0);
		KUNIT_EXPECT_EQ(test, default_content, LIBRA_EPDC_CONTENT_GRAPHICS);
	}
}

static void first_commit_paints_whole_panel_and_releases_screen_lock(struct kunit *test)
{
	struct kms_rig *r = new_kms_rig(test);
	struct layer primary = { .fb = new_r8_fb(test, r, PANEL_W, PANEL_H, 0x40) };

	KUNIT_ASSERT_EQ(test, commit_primary(test, r, &primary), 0);

	KUNIT_EXPECT_EQ(test, r->begins, 1);
	KUNIT_EXPECT_EQ(test, r->shows, 1);
	KUNIT_EXPECT_FALSE(test, r->locked);
	expect_damage_exact(test, r, rect(0, 0, PANEL_W, PANEL_H));
	KUNIT_EXPECT_EQ(test, r->photos.n, 0);
	KUNIT_EXPECT_FALSE(test, r->stay);
	expect_all_pixels(test, r, 0x40);
}

static void damage_clips_limit_what_is_read_and_reported(struct kunit *test)
{
	static const struct drm_mode_rect clip = { 4, 6, 12, 10 };
	struct kms_rig *r = new_kms_rig(test);
	struct drm_framebuffer *fb = new_r8_fb(test, r, PANEL_W, PANEL_H, 0xff);
	struct layer primary = { .fb = fb };

	KUNIT_ASSERT_EQ(test, commit_primary(test, r, &primary), 0);
	poke_r8(test, fb, 5, 7, 0x00);
	poke_r8(test, fb, 30, 30, 0x00);
	primary.clips = &clip;
	primary.nclips = 1;

	KUNIT_ASSERT_EQ(test, commit_primary(test, r, &primary), 0);

	KUNIT_EXPECT_EQ(test, r->shows, 2);
	expect_damage_exact(test, r, rect(4, 6, 8, 4));
	expect_pixel(test, r, 5, 7, 0x00);
	expect_pixel(test, r, 30, 30, 0xff);
}

static void damage_clip_outside_shown_source_skips_screen_entirely(struct kunit *test)
{
	static const struct drm_mode_rect offscreen_clip = { PANEL_W, 0, PANEL_W + 8, 4 };
	struct kms_rig *r = new_kms_rig(test);
	struct layer primary = {
		.fb = new_r8_fb(test, r, PANEL_W + 8, PANEL_H, 0xff),
		.sw = PANEL_W,
	};

	KUNIT_ASSERT_EQ(test, commit_primary(test, r, &primary), 0);
	primary.clips = &offscreen_clip;
	primary.nclips = 1;

	KUNIT_ASSERT_EQ(test, commit_primary(test, r, &primary), 0);

	KUNIT_EXPECT_EQ(test, r->begins, 1);
	KUNIT_EXPECT_EQ(test, r->shows, 1);
}

static void portrait_primary_rotated_270_maps_pixels_and_damage_clips(struct kunit *test)
{
	static const struct drm_mode_rect pixel_clip = { 1, 2, 2, 3 };
	struct kms_rig *r = new_kms_rig(test);
	struct drm_framebuffer *portrait = new_r8_fb(test, r, PANEL_H, PANEL_W, 0xff);
	struct layer primary = { .fb = portrait, .rotation = DRM_MODE_ROTATE_270 };

	/* (1, 2) in 48x64 rotated 270 lands at (64 - 1 - 2, 1) = (61, 1) on the 64x48 panel */
	poke_r8(test, portrait, 1, 2, 0x00);
	KUNIT_ASSERT_EQ(test, commit_primary(test, r, &primary), 0);

	expect_pixel(test, r, 61, 1, 0x00);
	expect_pixel(test, r, 1, 2, 0xff);

	poke_r8(test, portrait, 1, 2, 0x80);
	primary.clips = &pixel_clip;
	primary.nclips = 1;
	KUNIT_ASSERT_EQ(test, commit_primary(test, r, &primary), 0);

	expect_damage_exact(test, r, rect(61, 1, 1, 1));
	expect_pixel(test, r, 61, 1, 0x80);
}

static void xrgb8888_primary_converts_to_gray_with_bt601(struct kunit *test)
{
	struct kms_rig *r = new_kms_rig(test);
	struct layer primary = { .fb = new_xrgb_fb(test, r, PANEL_W, PANEL_H, 0x40) };

	KUNIT_ASSERT_EQ(test, commit_primary(test, r, &primary), 0);

	expect_pixel(test, r, 0, 0, 0x40);
	expect_pixel(test, r, PANEL_W - 1, PANEL_H - 1, 0x40);
}

static void xrgb8888_rotated_clip_converts_only_clipped_source_area(struct kunit *test)
{
	static const struct drm_mode_rect pixel_clip = { 1, 2, 2, 3 };
	struct kms_rig *r = new_kms_rig(test);
	struct drm_framebuffer *portrait = new_xrgb_fb(test, r, PANEL_H, PANEL_W, 0xff);
	struct layer primary = { .fb = portrait, .rotation = DRM_MODE_ROTATE_270 };

	KUNIT_ASSERT_EQ(test, commit_primary(test, r, &primary), 0);
	poke_xrgb(test, portrait, 1, 2, 0x00404040);
	primary.clips = &pixel_clip;
	primary.nclips = 1;

	KUNIT_ASSERT_EQ(test, commit_primary(test, r, &primary), 0);

	expect_pixel(test, r, 61, 1, 0x40);
	expect_pixel(test, r, 1, 2, 0xff);
}

static void photo_overlay_is_composed_on_top_and_clipped_at_crtc_edge(struct kunit *test)
{
	struct kms_rig *r = new_kms_rig(test);
	struct layer layers[2] = {
		{ .fb = new_r8_fb(test, r, PANEL_W, PANEL_H, 0xff) },
		{ .fb = new_r8_fb(test, r, 8, 8, 0x80), .x = 10, .y = 12,
		  .content = LIBRA_EPDC_CONTENT_PHOTO },
	};

	KUNIT_ASSERT_EQ(test, commit_planes(test, r, layers, 2), 0);

	expect_pixel(test, r, 10, 12, 0x80);
	expect_pixel(test, r, 10, 11, 0xff);
	expect_single_photo(test, r, rect(10, 12, 8, 8));

	layers[1].x = PANEL_W - 4;
	KUNIT_ASSERT_EQ(test, commit_planes(test, r, layers, 2), 0);

	expect_single_photo(test, r, rect(PANEL_W - 4, 12, 4, 8));
}

static void overlay_only_commit_damages_only_the_overlay_not_untouched_primary(struct kunit *test)
{
	struct kms_rig *r = new_kms_rig(test);
	struct layer primary = { .fb = new_r8_fb(test, r, PANEL_W, PANEL_H, 0xff) };
	struct layer overlay = { .fb = new_r8_fb(test, r, 8, 8, 0x80), .x = 10, .y = 12 };

	KUNIT_ASSERT_EQ(test, commit_primary(test, r, &primary), 0);

	KUNIT_ASSERT_EQ(test, commit_overlay_only(test, r, 1, &overlay), 0);

	expect_damage_exact(test, r, rect(10, 12, 8, 8));
	expect_pixel(test, r, 10, 12, 0x80);
	expect_pixel(test, r, 0, 0, 0xff);
}

static void graphics_overlay_above_photo_plane_occludes_photo_content(struct kunit *test)
{
	struct kms_rig *r = new_kms_rig(test);
	struct layer layers[3] = {
		{ .fb = new_r8_fb(test, r, PANEL_W, PANEL_H, 0xc0),
		  .content = LIBRA_EPDC_CONTENT_PHOTO },
		{ .fb = new_r8_fb(test, r, 20, 10, 0xff), .x = 10, .y = 10,
		  .content = LIBRA_EPDC_CONTENT_GRAPHICS },
		{ .fb = new_r8_fb(test, r, 6, 4, 0x40), .x = 14, .y = 12,
		  .content = LIBRA_EPDC_CONTENT_PHOTO },
	};

	KUNIT_ASSERT_EQ(test, commit_planes(test, r, layers, 3), 0);

	expect_photo_pixel(test, r, 0, 0, true);
	expect_photo_pixel(test, r, 11, 11, false);
	expect_photo_pixel(test, r, 15, 13, true);
}

static void moving_overlay_damages_old_and_new_positions_despite_small_clips(struct kunit *test)
{
	static const struct drm_mode_rect primary_dummy_clip = { 30, 12, 31, 13 };
	static const struct drm_mode_rect overlay_dummy_clip = { 0, 0, 1, 1 };
	struct kms_rig *r = new_kms_rig(test);
	struct layer layers[2] = {
		{ .fb = new_r8_fb(test, r, PANEL_W, PANEL_H, 0xff),
		  .clips = &primary_dummy_clip, .nclips = 1 },
		{ .fb = new_r8_fb(test, r, 8, 8, 0x80), .x = 10, .y = 12,
		  .clips = &overlay_dummy_clip, .nclips = 1 },
	};

	KUNIT_ASSERT_EQ(test, commit_planes(test, r, layers, 2), 0);

	layers[1].x = 30;
	KUNIT_ASSERT_EQ(test, commit_planes(test, r, layers, 2), 0);

	expect_damage_union(test, r, rect(10, 12, 8, 8), rect(30, 12, 8, 8));
	expect_pixel(test, r, 10, 12, 0xff);
	expect_pixel(test, r, 30, 12, 0x80);
}

static void changing_overlay_content_or_hiding_it_damages_its_area(struct kunit *test)
{
	static const struct drm_mode_rect primary_dummy_clip = { 30, 12, 31, 13 };
	static const struct drm_mode_rect overlay_dummy_clip = { 0, 0, 1, 1 };
	struct kms_rig *r = new_kms_rig(test);
	struct layer layers[2] = {
		{ .fb = new_r8_fb(test, r, PANEL_W, PANEL_H, 0xff),
		  .clips = &primary_dummy_clip, .nclips = 1 },
		{ .fb = new_r8_fb(test, r, 8, 8, 0x80), .x = 30, .y = 12,
		  .clips = &overlay_dummy_clip, .nclips = 1 },
	};

	KUNIT_ASSERT_EQ(test, commit_planes(test, r, layers, 2), 0);

	layers[1].content = LIBRA_EPDC_CONTENT_PHOTO;
	KUNIT_ASSERT_EQ(test, commit_planes(test, r, layers, 2), 0);
	expect_damage_exact(test, r, rect(30, 12, 8, 8));

	KUNIT_ASSERT_EQ(test, commit_planes(test, r, layers, 1), 0);
	expect_damage_exact(test, r, rect(30, 12, 8, 8));
	expect_pixel(test, r, 30, 12, 0xff);
	KUNIT_EXPECT_EQ(test, r->photos.n, 0);
}

static void test_only_commit_validates_without_touching_screen(struct kunit *test)
{
	struct kms_rig *r = new_kms_rig(test);
	struct layer valid = { .fb = new_r8_fb(test, r, PANEL_W, PANEL_H, 0xff) };

	KUNIT_EXPECT_EQ(test, check_primary(test, r, &valid), 0);
	KUNIT_EXPECT_EQ(test, r->begins + r->shows, 0);
}

static void atomic_check_rejects_partial_or_missing_primary_and_any_scaling(struct kunit *test)
{
	struct kms_rig *r = new_kms_rig(test);
	struct drm_framebuffer *full = new_r8_fb(test, r, PANEL_W, PANEL_H, 0xff);
	struct drm_framebuffer *small = new_r8_fb(test, r, 8, 8, 0xff);
	struct layer partial_primary = { .fb = small, .x = 4, .y = 4 };
	struct layer scaled_primary = { .fb = full, .cw = PANEL_W / 2, .ch = PANEL_H / 2 };
	struct layer scaled_overlay[2] = {
		{ .fb = full },
		{ .fb = small, .cw = 16, .ch = 16 },
	};

	KUNIT_EXPECT_EQ(test, check_primary(test, r, &partial_primary), -EINVAL);
	KUNIT_EXPECT_EQ(test, check_planes(test, r, NULL, 0), -EINVAL);
	KUNIT_EXPECT_EQ(test, check_primary(test, r, &scaled_primary), -ERANGE);
	KUNIT_EXPECT_EQ(test, check_planes(test, r, scaled_overlay, 2), -ERANGE);
}

static void atomic_check_rejects_any_mode_other_than_native_panel_mode(struct kunit *test)
{
	struct kms_rig *r = new_kms_rig(test);
	struct drm_display_mode half_width_mode = r->kms.mode;
	struct layer half_primary = { .fb = new_r8_fb(test, r, PANEL_W / 2, PANEL_H, 0xff) };

	half_width_mode.hdisplay = PANEL_W / 2;
	half_width_mode.htotal = PANEL_W / 2;
	half_width_mode.hsync_start = PANEL_W / 2;
	half_width_mode.hsync_end = PANEL_W / 2;

	KUNIT_EXPECT_EQ(test, check_mode(test, r, &half_width_mode, &half_primary), -EINVAL);
}

static void disabling_crtc_blanks_to_white_to_stay_and_reenabling_redraws_whole(struct kunit *test)
{
	static const struct drm_mode_rect small_clip = { 0, 0, 2, 2 };
	struct kms_rig *r = new_kms_rig(test);
	struct layer primary = { .fb = new_r8_fb(test, r, PANEL_W, PANEL_H, 0x40) };

	KUNIT_ASSERT_EQ(test, commit_primary(test, r, &primary), 0);

	KUNIT_ASSERT_EQ(test, commit_disable(test, r), 0);
	KUNIT_EXPECT_EQ(test, r->shows, 2);
	KUNIT_EXPECT_TRUE(test, r->stay);
	expect_damage_exact(test, r, rect(0, 0, PANEL_W, PANEL_H));
	expect_all_pixels(test, r, 0xff);

	primary.clips = &small_clip;
	primary.nclips = 1;
	KUNIT_ASSERT_EQ(test, commit_primary(test, r, &primary), 0);
	KUNIT_EXPECT_EQ(test, r->shows, 3);
	KUNIT_EXPECT_FALSE(test, r->stay);
	expect_damage_exact(test, r, rect(0, 0, PANEL_W, PANEL_H));
	expect_pixel(test, r, PANEL_W - 1, PANEL_H - 1, 0x40);
}

static void unplugged_device_sends_nothing_further_to_screen(struct kunit *test)
{
	struct kms_rig *r = new_kms_rig(test);
	struct layer primary = { .fb = new_r8_fb(test, r, PANEL_W, PANEL_H, 0x40) };

	KUNIT_ASSERT_EQ(test, commit_primary(test, r, &primary), 0);
	KUNIT_EXPECT_EQ(test, r->shows, 1);

	drm_dev_unplug(&r->drm);
	drm_atomic_helper_shutdown(&r->drm);

	KUNIT_EXPECT_EQ(test, r->shows, 1);
	KUNIT_EXPECT_EQ(test, r->begins, 1);
}

static struct kunit_case epdc_kms_test_cases[] = {
	KUNIT_CASE(kms_exposes_crtc_encoder_dpi_connector_mode_and_orientation),
	KUNIT_CASE(every_plane_has_expected_type_formats_immutable_zpos_and_epd_content),
	KUNIT_CASE(first_commit_paints_whole_panel_and_releases_screen_lock),
	KUNIT_CASE(damage_clips_limit_what_is_read_and_reported),
	KUNIT_CASE(damage_clip_outside_shown_source_skips_screen_entirely),
	KUNIT_CASE(portrait_primary_rotated_270_maps_pixels_and_damage_clips),
	KUNIT_CASE(xrgb8888_primary_converts_to_gray_with_bt601),
	KUNIT_CASE(xrgb8888_rotated_clip_converts_only_clipped_source_area),
	KUNIT_CASE(photo_overlay_is_composed_on_top_and_clipped_at_crtc_edge),
	KUNIT_CASE(overlay_only_commit_damages_only_the_overlay_not_untouched_primary),
	KUNIT_CASE(graphics_overlay_above_photo_plane_occludes_photo_content),
	KUNIT_CASE(moving_overlay_damages_old_and_new_positions_despite_small_clips),
	KUNIT_CASE(changing_overlay_content_or_hiding_it_damages_its_area),
	KUNIT_CASE(test_only_commit_validates_without_touching_screen),
	KUNIT_CASE(atomic_check_rejects_partial_or_missing_primary_and_any_scaling),
	KUNIT_CASE(atomic_check_rejects_any_mode_other_than_native_panel_mode),
	KUNIT_CASE(disabling_crtc_blanks_to_white_to_stay_and_reenabling_redraws_whole),
	KUNIT_CASE(unplugged_device_sends_nothing_further_to_screen),
	{}
};

static struct kunit_suite epdc_kms_test_suite = {
	.name = "libra-epdc-kms",
	.test_cases = epdc_kms_test_cases,
};

kunit_test_suite(epdc_kms_test_suite);

MODULE_DESCRIPTION("KUnit tests of the libra-epdc KMS side");
MODULE_LICENSE("GPL");
MODULE_IMPORT_NS("EXPORTED_FOR_KUNIT_TESTING");
