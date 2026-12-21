// SPDX-License-Identifier: GPL-2.0
/*
 * Copyright (C) 2026 Kuersat Akmaz
 *
 * epdc_kms: the DRM/KMS objects and what a commit does (epdc_kms.h).
 */
#include <drm/drm_atomic.h>
#include <drm/drm_atomic_helper.h>
#include <drm/drm_blend.h>
#include <drm/drm_damage_helper.h>
#include <drm/drm_drv.h>
#include <drm/drm_format_helper.h>
#include <drm/drm_fourcc.h>
#include <drm/drm_framebuffer.h>
#include <drm/drm_gem.h>
#include <drm/drm_gem_atomic_helper.h>
#include <drm/drm_gem_framebuffer_helper.h>
#include <drm/drm_mode_config.h>
#include <drm/drm_modeset_helper.h>
#include <drm/drm_print.h>
#include <drm/drm_probe_helper.h>
#include <drm/drm_property.h>
#include <kunit/visibility.h>
#include <linux/bits.h>
#include <linux/err.h>
#include <linux/export.h>
#include <linux/iosys-map.h>
#include <linux/slab.h>
#include <linux/string.h>

#include "epdc_kms.h"

static const u32 formats[] = { DRM_FORMAT_R8, DRM_FORMAT_XRGB8888 };	/* S8 */
static const u64 modifiers[] = { DRM_FORMAT_MOD_LINEAR, DRM_FORMAT_MOD_INVALID };

static const struct drm_prop_enum_list contents[] = {				/* S13 */
	{ LIBRA_EPDC_CONTENT_GRAPHICS, LIBRA_EPDC_CONTENT_GRAPHICS_NAME },
	{ LIBRA_EPDC_CONTENT_PHOTO, LIBRA_EPDC_CONTENT_PHOTO_NAME },
	{ LIBRA_EPDC_CONTENT_MOTION, LIBRA_EPDC_CONTENT_MOTION_NAME },
};

/* ------------------------------------------------------------------------------------------ */
/* framebuffers: XRGB8888 with its gray copy, made with the buffer (S8, S29)                   */

struct epdc_fb {
	struct drm_framebuffer base; /* first: drm_gem_fb_destroy() frees the struct */
	u8 *gray;				/* XRGB8888 only: width x height, width per line */
	void *line;				/* ... the conversion's line buffer */
	struct drm_format_conv_state conv;
};

static struct epdc_fb *to_epdc_fb(struct drm_framebuffer *fb)
{
	return container_of(fb, struct epdc_fb, base);
}

static void fb_destroy(struct drm_framebuffer *fb)
{
	struct epdc_fb *f = to_epdc_fb(fb);

	kvfree(f->gray);
	kfree(f->line);
	drm_gem_fb_destroy(fb);
}

static const struct drm_framebuffer_funcs fb_funcs = {
	.destroy = fb_destroy,
	.create_handle = drm_gem_fb_create_handle,
	.dirty = drm_atomic_helper_dirtyfb,				/* S15 */
};

struct drm_framebuffer *epdc_kms_fb_create(struct drm_device *drm,
					   const struct drm_mode_fb_cmd2 *cmd,
					   struct drm_gem_object **objs)
{
	const struct drm_format_info *info =
		drm_get_format_info(drm, cmd->pixel_format, cmd->modifier[0]);
	struct epdc_fb *f;
	u64 min_size;
	int ret;

	if (!drm_any_plane_has_format(drm, cmd->pixel_format, cmd->modifier[0]) ||
	    info->num_planes != 1)
		return ERR_PTR(-EINVAL);					/* S26 */
	min_size = (u64)(cmd->height - 1) * cmd->pitches[0] +
		   drm_format_info_min_pitch(info, 0, cmd->width) + cmd->offsets[0];
	if (!cmd->width || !cmd->height || objs[0]->size < min_size)
		return ERR_PTR(-EINVAL);
	f = kzalloc_obj(*f);
	if (!f)
		return ERR_PTR(-ENOMEM);
	if (cmd->pixel_format == DRM_FORMAT_XRGB8888) {
		f->gray = kvmalloc_array(cmd->width, cmd->height, GFP_KERNEL_ACCOUNT);
		f->line = kmalloc_array(cmd->width, 4, GFP_KERNEL_ACCOUNT);
		if (!f->gray || !f->line) {
			ret = -ENOMEM;
			goto fail;
		}
		f->conv = (struct drm_format_conv_state)
			DRM_FORMAT_CONV_STATE_INIT_PREALLOCATED(f->line, cmd->width * 4);
	}
	drm_helper_mode_fill_fb_struct(drm, &f->base, info, cmd);
	f->base.obj[0] = objs[0];
	ret = drm_framebuffer_init(drm, &f->base, &fb_funcs);
	if (ret)
		goto fail;
	return &f->base;

fail:
	kvfree(f->gray);
	kfree(f->line);
	kfree(f);
	return ERR_PTR(ret);
}
EXPORT_SYMBOL_IF_KUNIT(epdc_kms_fb_create);

static struct drm_framebuffer *fb_create(struct drm_device *drm, struct drm_file *file,
					 const struct drm_format_info *info,
					 const struct drm_mode_fb_cmd2 *cmd)
{
	struct drm_gem_object *obj = drm_gem_object_lookup(file, cmd->handles[0]);
	struct drm_framebuffer *fb;

	if (!obj)
		return ERR_PTR(-ENOENT);
	fb = epdc_kms_fb_create(drm, cmd, &obj);
	if (IS_ERR(fb))
		drm_gem_object_put(obj);
	return fb;
}

/* ------------------------------------------------------------------------------------------ */
/* planes                                                                                     */

struct epdc_plane_state {
	struct drm_shadow_plane_state base;
	u64 content;				/* EPD_CONTENT */
	bool untouched; /* added only for composition by crtc_atomic_check */
};

static struct epdc_plane_state *to_state(struct drm_plane_state *s)
{
	return container_of(to_drm_shadow_plane_state(s), struct epdc_plane_state, base);
}

/* a plane knows its KMS object (for EPD_CONTENT) */
struct epdc_kms_plane {
	struct drm_plane base;
	struct epdc_kms *k;
};

static struct epdc_kms *to_kms(struct drm_plane *plane)
{
	return container_of(plane, struct epdc_kms_plane, base)->k;
}

static void plane_reset(struct drm_plane *plane)
{
	struct epdc_plane_state *s;

	if (plane->state) {
		plane->funcs->atomic_destroy_state(plane, plane->state);
		plane->state = NULL;
	}
	s = kzalloc_obj(*s);
	if (s)
		__drm_gem_reset_shadow_plane(plane, &s->base);
}

static struct drm_plane_state *plane_duplicate_state(struct drm_plane *plane)
{
	struct epdc_plane_state *s;

	if (!plane->state)
		return NULL;
	s = kzalloc_obj(*s);
	if (!s)
		return NULL;
	__drm_gem_duplicate_shadow_plane_state(plane, &s->base);
	s->content = to_state(plane->state)->content;
	s->untouched = false;
	return &s->base.base;
}

static void plane_destroy_state(struct drm_plane *plane, struct drm_plane_state *state)
{
	struct epdc_plane_state *s = to_state(state);

	__drm_gem_destroy_shadow_plane_state(&s->base);
	kfree(s);
}

static int plane_set_property(struct drm_plane *plane, struct drm_plane_state *state,
			      struct drm_property *property, u64 val)
{
	if (property != to_kms(plane)->content)
		return -EINVAL;
	to_state(state)->content = val;
	return 0;
}

static int plane_get_property(struct drm_plane *plane, const struct drm_plane_state *state,
			      struct drm_property *property, u64 *val)
{
	if (property != to_kms(plane)->content)
		return -EINVAL;
	*val = to_state((struct drm_plane_state *)state)->content;
	return 0;
}

static bool plane_format_mod_supported(struct drm_plane *plane, u32 format, u64 modifier)
{
	return modifier == DRM_FORMAT_MOD_LINEAR;
}

static const struct drm_plane_funcs plane_funcs = {
	.update_plane = drm_atomic_helper_update_plane,
	.disable_plane = drm_atomic_helper_disable_plane,
	.reset = plane_reset,
	.atomic_duplicate_state = plane_duplicate_state,
	.atomic_destroy_state = plane_destroy_state,
	.atomic_set_property = plane_set_property,
	.atomic_get_property = plane_get_property,
	.format_mod_supported = plane_format_mod_supported,
};

/* S9, S10: no scaling; the primary covers the CRTC, overlays anywhere */
static int plane_atomic_check(struct drm_plane *plane, struct drm_atomic_commit *state)
{
	struct drm_plane_state *ps = drm_atomic_get_new_plane_state(state, plane);
	struct drm_crtc_state *crtc_state = NULL;

	if (ps->crtc)
		crtc_state = drm_atomic_get_new_crtc_state(state, ps->crtc);
	return drm_atomic_helper_check_plane_state(ps, crtc_state, DRM_PLANE_NO_SCALING,
						   DRM_PLANE_NO_SCALING,
						   plane->type != DRM_PLANE_TYPE_PRIMARY, true);
}

/* nothing per plane: the CRTC's flush puts all planes of a commit together (crtc_atomic_flush) */
static void plane_atomic_update(struct drm_plane *plane, struct drm_atomic_commit *state)
{
}

static const struct drm_plane_helper_funcs plane_helper_funcs = {
	.atomic_check = plane_atomic_check,
	.atomic_update = plane_atomic_update,
	DRM_GEM_SHADOW_PLANE_HELPER_FUNCS,
};

/* ------------------------------------------------------------------------------------------ */
/* the commit: visible planes into the next image where something changed                     */

static struct epdc_rect to_rect(struct drm_rect r)
{
	if (drm_rect_width(&r) <= 0 || drm_rect_height(&r) <= 0)
		return (struct epdc_rect){ 0, 0, 0, 0 };
	return (struct epdc_rect){ r.x1, r.y1, drm_rect_width(&r), drm_rect_height(&r) };
}

/* what a visible plane shows, as epdc_compose takes it (R8 directly, XRGB8888 its gray copy) */
static struct epdc_plane describe(struct drm_plane_state *ps)
{
	struct drm_framebuffer *fb = ps->fb;
	struct epdc_plane p = {
		.src_rect = DRM_RECT_INIT(ps->src.x1 >> 16, ps->src.y1 >> 16,
					  drm_rect_width(&ps->src) >> 16,
					  drm_rect_height(&ps->src) >> 16),
		.dst = ps->dst,
		.rotation = ps->rotation,
		.content = to_state(ps)->content,
	};

	if (fb->format->format == DRM_FORMAT_XRGB8888)
		p.src = (struct epdc_source){ to_epdc_fb(fb)->gray, fb->width, fb->width,
					      fb->height };
	else
		p.src = (struct epdc_source){ to_drm_shadow_plane_state(ps)->data[0].vaddr,
					      fb->pitches[0], fb->width, fb->height };
	return p;
}

/* XRGB8888: the plane's source in gray (S8), with the standard helper */
static void to_gray(struct drm_plane_state *ps, struct epdc_rect area)
{
	struct epdc_fb *f = to_epdc_fb(ps->fb);
	struct drm_rect src = DRM_RECT_INIT(ps->src.x1 >> 16, ps->src.y1 >> 16,
					    drm_rect_width(&ps->src) >> 16,
					    drm_rect_height(&ps->src) >> 16);
	struct drm_rect clip = DRM_RECT_INIT(area.x, area.y, area.w, area.h);
	unsigned int pitch = ps->fb->width;
	struct iosys_map dst;

	/* only what the area shows of it: the area in the plane, back through its rotation */
	if (!drm_rect_intersect(&clip, &ps->dst))
		return;
	drm_rect_translate(&clip, -ps->dst.x1, -ps->dst.y1);
	drm_rect_rotate_inv(&clip, drm_rect_width(&src), drm_rect_height(&src),
			    ps->rotation & DRM_MODE_ROTATE_MASK);
	drm_rect_translate(&clip, src.x1, src.y1);
	if (!drm_rect_intersect(&clip, &src))
		return;
	dst = (struct iosys_map)IOSYS_MAP_INIT_VADDR(f->gray + clip.y1 * ps->fb->width + clip.x1);
	drm_fb_xrgb8888_to_gray8(&dst, &pitch, to_drm_shadow_plane_state(ps)->data, ps->fb, &clip,
				 &f->conv);
}

/*
 * The damage of a plane in this commit (S20): its damage clips; where it was and is when it
 * appears, goes, moves, turns or changes its content kind.
 */
static void plane_damage(struct epdc_kms *k, struct drm_plane_state *old,
			 struct drm_plane_state *new)
{
	struct drm_atomic_helper_damage_iter it;
	struct epdc_plane p;
	struct drm_rect clip;

	if (old->visible != new->visible ||
	    (new->visible &&
	     (!drm_rect_equals(&old->dst, &new->dst) || old->rotation != new->rotation ||
	      to_state(old)->content != to_state(new)->content))) {
		if (old->visible)
			epdc_region_cover(&k->damage, to_rect(old->dst));
		if (new->visible)
			epdc_region_cover(&k->damage, to_rect(new->dst));
		return;
	}
	if (!new->visible)
		return;
	p = describe(new);
	drm_atomic_helper_damage_iter_init(&it, old, new);
	drm_atomic_for_each_plane_damage(&it, &clip)
		epdc_region_cover(&k->damage, to_rect(epdc_compose_damage(&p, clip)));
}

static void crtc_atomic_flush(struct drm_crtc *crtc, struct drm_atomic_commit *state)
{
	struct epdc_kms *k = container_of(crtc, struct epdc_kms, crtc);
	struct epdc_show show = { 0 };
	u32 i, j, n = 0;
	u8 *next;
	int idx;

	/* a device that was removed has no screen any more */
	if (!drm_atomic_get_new_crtc_state(state, crtc)->active || !drm_dev_enter(crtc->dev, &idx))
		return;
	epdc_region_clear(&k->damage);
	epdc_region_clear(&k->photos);
	/*
	 * The planes as this commit has them, never as they are now (a later commit may have
	 * swapped a plane's state already). Every plane on the CRTC is in the commit
	 * (crtc_atomic_check()): one that is not shows nothing, before and after.
	 */
	for (i = 0; i < EPDC_KMS_PLANES; i++) {
		struct drm_plane_state *new = drm_atomic_get_new_plane_state(state, k->planes[i]);
		struct drm_plane_state *old = drm_atomic_get_old_plane_state(state, k->planes[i]);

		k->shown[i] = new && new->visible ? new : NULL;
		if (!new)
			continue;
		if (!to_state(new)->untouched)
			plane_damage(k, old, new);
		if (!new->visible)
			continue;
		k->visible[n++] = describe(new);
		/* S14: the topmost covering plane decides whether an area is photo or not */
		if (to_state(new)->content == LIBRA_EPDC_CONTENT_PHOTO)
			epdc_region_cover(&k->photos, to_rect(new->dst));
		else if (k->photos.n)
			epdc_region_cut(&k->photos, to_rect(new->dst));
	}
	if (!k->damage.n)
		goto out;
	for (i = 0; i < EPDC_KMS_PLANES; i++)
		if (k->shown[i] && k->shown[i]->fb->format->format == DRM_FORMAT_XRGB8888)
			for (j = 0; j < k->damage.n; j++)
				to_gray(k->shown[i], k->damage.r[j]);
	next = k->screen->begin(k->screen_data);
	for (i = 0; i < k->damage.n; i++) {
		struct epdc_rect r = k->damage.r[i];

		epdc_compose(next, NULL, k->panel.w, k->panel.h, k->visible, n,
			     DRM_RECT_INIT(r.x, r.y, r.w, r.h));
	}
	show.damage = k->damage.r;
	show.ndamage = k->damage.n;
	show.photos = k->photos.r;
	show.nphotos = k->photos.n;
	k->screen->show(k->screen_data, &show);
out:
	drm_dev_exit(idx);
}

/*
 * S22: off is white, cleaned to stand. The next image after it is whole by the standard: turning
 * on is a modeset, for which the damage helper reports every plane whole.
 */
static void crtc_atomic_disable(struct drm_crtc *crtc, struct drm_atomic_commit *state)
{
	struct epdc_kms *k = container_of(crtc, struct epdc_kms, crtc);
	struct epdc_rect all = { 0, 0, k->panel.w, k->panel.h };
	struct epdc_show show = { .damage = &all, .ndamage = 1, .stay = true };
	int idx;

	if (!drm_dev_enter(crtc->dev, &idx))
		return;
	memset(k->screen->begin(k->screen_data), 0xff, k->panel.w * k->panel.h);
	k->screen->show(k->screen_data, &show);
	drm_dev_exit(idx);
}

static enum drm_mode_status crtc_mode_valid(struct drm_crtc *crtc,
					    const struct drm_display_mode *mode)
{
	return drm_crtc_helper_mode_valid_fixed(crtc, mode,
						&container_of(crtc, struct epdc_kms, crtc)->mode);
}

static int crtc_atomic_check(struct drm_crtc *crtc, struct drm_atomic_commit *state)
{
	struct epdc_kms *k = container_of(crtc, struct epdc_kms, crtc);
	struct drm_crtc_state *cs = drm_atomic_get_new_crtc_state(state, crtc);
	u32 i, in_commit = 0;
	int ret;

	if (cs->enable) {
		ret = drm_atomic_helper_check_crtc_primary_plane(cs);
		if (ret)
			return ret;
	}
	for (i = 0; i < EPDC_KMS_PLANES; i++)
		if (drm_atomic_get_new_plane_state(state, k->planes[i]))
			in_commit |= BIT(i);
	ret = drm_atomic_add_affected_planes(state, crtc);
	if (ret)
		return ret;
	for (i = 0; i < EPDC_KMS_PLANES; i++) {
		struct drm_plane_state *ps = drm_atomic_get_new_plane_state(state, k->planes[i]);

		if (ps)
			to_state(ps)->untouched = !(in_commit & BIT(i));
	}
	return 0;
}

static const struct drm_crtc_helper_funcs crtc_helper_funcs = {
	.mode_valid = crtc_mode_valid,
	.atomic_check = crtc_atomic_check,
	.atomic_flush = crtc_atomic_flush,
	.atomic_disable = crtc_atomic_disable,
};

static const struct drm_crtc_funcs crtc_funcs = {
	.reset = drm_atomic_helper_crtc_reset,
	.set_config = drm_atomic_helper_set_config,
	.page_flip = drm_atomic_helper_page_flip,
	.atomic_duplicate_state = drm_atomic_helper_crtc_duplicate_state,
	.atomic_destroy_state = drm_atomic_helper_crtc_destroy_state,
};

/* ------------------------------------------------------------------------------------------ */
/* connector: the panel's one mode, always connected (S4, S5, S6)                              */

static int connector_get_modes(struct drm_connector *connector)
{
	struct epdc_kms *k = container_of(connector, struct epdc_kms, connector);

	return drm_connector_helper_get_modes_fixed(connector, &k->mode);
}

static const struct drm_connector_helper_funcs connector_helper_funcs = {
	.get_modes = connector_get_modes,
};

static const struct drm_connector_funcs connector_funcs = {
	.reset = drm_atomic_helper_connector_reset,
	.fill_modes = drm_helper_probe_single_connector_modes,
	.atomic_duplicate_state = drm_atomic_helper_connector_duplicate_state,
	.atomic_destroy_state = drm_atomic_helper_connector_destroy_state,
};

/* ------------------------------------------------------------------------------------------ */

static const struct drm_mode_config_funcs config_funcs = {
	.fb_create = fb_create,
	.atomic_check = drm_atomic_helper_check,
	.atomic_commit = drm_atomic_helper_commit,
};

static int init_plane(struct epdc_kms *k, u32 zpos)
{
	enum drm_plane_type type = zpos ? DRM_PLANE_TYPE_OVERLAY : DRM_PLANE_TYPE_PRIMARY;
	struct epdc_kms_plane *kp;
	struct drm_plane *p;
	int ret;

	kp = drmm_universal_plane_alloc(k->drm, struct epdc_kms_plane, base, 1, &plane_funcs,
					formats, ARRAY_SIZE(formats), modifiers, type, NULL);
	if (IS_ERR(kp))
		return PTR_ERR(kp);
	kp->k = k;
	p = &kp->base;
	drm_plane_helper_add(p, &plane_helper_funcs);
	ret = drm_plane_create_zpos_immutable_property(p, zpos);			/* S7 */
	if (!ret)
		ret = drm_plane_create_rotation_property(p, DRM_MODE_ROTATE_0, /* S11 */
							 DRM_MODE_ROTATE_0 | DRM_MODE_ROTATE_90 |
								 DRM_MODE_ROTATE_180 |
								 DRM_MODE_ROTATE_270);
	if (ret)
		return ret;
	drm_plane_enable_fb_damage_clips(p); /* S12 */
	drm_object_attach_property(&p->base, k->content, LIBRA_EPDC_CONTENT_GRAPHICS);
	k->planes[zpos] = p;
	return 0;
}

int epdc_kms_init(struct epdc_kms *k, struct drm_device *drm, const struct epdc_kms_panel *panel,
		  const struct epdc_screen *screen, void *screen_data)
{
	u32 i;
	int ret;

	k->drm = drm;
	k->panel = *panel;
	k->screen = screen;
	k->screen_data = screen_data;
	k->mode = (struct drm_display_mode){
		DRM_MODE_INIT(panel->hz, panel->w, panel->h, panel->width_mm, panel->height_mm)
	};
	drm_mode_set_name(&k->mode);

	ret = drmm_mode_config_init(drm);
	if (ret)
		return ret;
	drm->mode_config.funcs = &config_funcs;
	drm->mode_config.min_width = 1;
	drm->mode_config.min_height = 1;
	drm->mode_config.max_width = 4096;
	drm->mode_config.max_height = 4096;

	k->content = drm_property_create_enum(drm, 0, LIBRA_EPDC_PROP_CONTENT, contents,
					      ARRAY_SIZE(contents));
	if (!k->content)
		return -ENOMEM;
	for (i = 0; i < EPDC_KMS_PLANES; i++) {
		ret = init_plane(k, i);
		if (ret)
			return ret;
	}

	ret = drmm_crtc_init_with_planes(drm, &k->crtc, k->planes[0], NULL, &crtc_funcs, NULL);
	if (ret)
		return ret;
	drm_crtc_helper_add(&k->crtc, &crtc_helper_funcs);

	ret = drmm_encoder_init(drm, &k->encoder, NULL, DRM_MODE_ENCODER_NONE, NULL);
	if (ret)
		return ret;
	k->encoder.possible_crtcs = drm_crtc_mask(&k->crtc);

	ret = drmm_connector_init(drm, &k->connector, &connector_funcs, DRM_MODE_CONNECTOR_DPI,
				  NULL);
	if (ret)
		return ret;
	drm_connector_helper_add(&k->connector, &connector_helper_funcs);
	ret = drm_connector_set_panel_orientation(&k->connector, panel->orientation);
	if (ret)
		return ret;
	ret = drm_connector_attach_encoder(&k->connector, &k->encoder);
	if (ret)
		return ret;

	drm_mode_config_reset(drm);
	return 0;
}
EXPORT_SYMBOL_IF_KUNIT(epdc_kms_init);
