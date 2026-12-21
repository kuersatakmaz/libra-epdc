/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Copyright (C) 2026 Kuersat Akmaz
 *
 * epdc_compose: the planes of a commit into the target image - what the panel is to show, in
 * native panel pixels - and the content map: per pixel the content kind (EPD_CONTENT,
 * docs/interface.md S13, S14) of the topmost plane that covers it.
 *
 * The sources are 8-bit gray: R8 as the programs draw it, XRGB8888 converted by the caller with the
 * standard helper drm_fb_xrgb8888_to_gray8() (S8). Rotation as DRM defines it (counter-clockwise,
 * drm_rect_rotate()): the Libra 2 held upright is DRM_MODE_ROTATE_270 of a 1264 x 1680 picture on
 * the 1680 x 1264 panel. No scaling, no reflection, no blending (S10).
 *
 * Pure: no hardware, no allocation. Tested by tests/epdc_compose_test.c.
 */
#ifndef EPDC_COMPOSE_H
#define EPDC_COMPOSE_H

#include <drm/drm_rect.h>
#include <linux/types.h>

/* a plane's picture: the whole framebuffer, 8-bit gray */
struct epdc_source {
	const u8 *pixels;
	u32 pitch;			/* bytes per line */
	u32 width, height;
};

struct epdc_plane {
	struct epdc_source src;
	struct drm_rect
		src_rect; /* in the framebuffer, whole pixels, as the atomic check clipped it */
	struct drm_rect dst;		/* on the panel (native CRTC coordinates), clipped */
	unsigned int rotation;		/* DRM_MODE_ROTATE_0, _90, _180 or _270 */
	u8 content;			/* enum libra_epdc_content */
};

/*
 * Paint area of the target image and of the content map (both w x h, one byte per pixel, w per
 * line; content may be NULL: then only the target) from planes, bottom first (planes[0] the
 * primary, then by zpos). A pixel no plane covers keeps its value (the primary covers the whole
 * CRTC, S9).
 */
void epdc_compose(u8 *target, u8 *content, u32 w, u32 h, const struct epdc_plane *planes, u32 n,
		  struct drm_rect area);

/*
 * The panel rectangle a damage clip of plane p's framebuffer (framebuffer pixels, as
 * FB_DAMAGE_CLIPS gives it) shows on; empty when the clip lies outside what the plane shows.
 */
struct drm_rect epdc_compose_damage(const struct epdc_plane *p, struct drm_rect clip);

#endif
