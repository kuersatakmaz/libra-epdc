/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Copyright (C) 2026 Kuersat Akmaz
 *
 * epdc_kms: the driver's DRM/KMS objects and what a commit does (docs/interface.md S4-S22,
 * S26, S29) - one CRTC, one encoder, one DPI connector with the panel's mode and orientation, a
 * primary and EPDC_KMS_OVERLAYS overlay planes with R8 and XRGB8888, rotation, damage clips and
 * EPD_CONTENT. Standard helpers wherever DRM has one: atomic check and commit, GEM shmem shadow
 * planes, the fixed-mode helpers, the damage iterator, drm_fb_xrgb8888_to_gray8(), the fake
 * VBLANK event once the commit is taken over (S17).
 *
 * It knows planes, not the panel's physics: a commit puts the visible planes into the next image
 * (epdc_compose) where something changed and hands it to the screen with the damage and the photo
 * planes. What the panel then does is below (epdc_engine through epdc_run).
 *
 * Tested by tests/epdc_kms_test.c against a fake screen.
 */
#ifndef EPDC_KMS_H
#define EPDC_KMS_H

#include <drm/drm_connector.h>
#include <drm/drm_crtc.h>
#include <drm/drm_encoder.h>
#include <drm/drm_modes.h>
#include <drm/drm_plane.h>
#include <linux/types.h>

#include "epdc_compose.h"
#include "epdc_engine.h"
#include "epdc_region.h"
#include "uapi/libra_epdc.h"

struct drm_gem_object;
struct drm_mode_fb_cmd2;

/* S7: one primary (zpos 0) and this many overlays (zpos 1..16); programs enumerate them */
#define EPDC_KMS_OVERLAYS	16
#define EPDC_KMS_PLANES		(1 + EPDC_KMS_OVERLAYS)
static_assert(EPDC_POLICY_RECTS >= EPDC_KMS_PLANES);

/* what the images go to: epdc_run in the driver, a fake in the tests */
struct epdc_screen {
	/* lock the next image and return it: native panel pixels, 8-bit gray, w per line */
	u8 *(*begin)(void *data);
	/* the next image is written; what changed (never waits for the panel); unlock */
	void (*show)(void *data, const struct epdc_show *s);
};

/* the panel's facts, from the driver below */
struct epdc_kms_panel {
	u32 w, h;			/* native pixels */
	u32 hz;				/* the frame rate the mode reports */
	u32 width_mm, height_mm;
	enum drm_panel_orientation orientation;
};

struct epdc_kms {
	struct drm_device *drm;
	struct drm_plane *planes[EPDC_KMS_PLANES];	/* by zpos: the primary first */
	struct drm_crtc crtc;
	struct drm_encoder encoder;
	struct drm_connector connector;
	struct drm_property *content;			/* EPD_CONTENT */
	struct drm_display_mode mode;
	struct epdc_kms_panel panel;
	const struct epdc_screen *screen;
	void *screen_data;
	/* the commit's scratch; commits run one after the other */
	struct epdc_plane visible[EPDC_KMS_PLANES];
	struct drm_plane_state *shown[EPDC_KMS_PLANES];	/* by plane; NULL: not visible */
	struct epdc_region photos;
	struct epdc_region damage;
};

/*
 * Set up the objects on drm (drmm-managed; the caller registers the device afterwards). The
 * driver's drm_driver needs DRIVER_GEM | DRIVER_MODESET | DRIVER_ATOMIC and the GEM shmem dumb
 * buffers. 0 or a negative error.
 */
int epdc_kms_init(struct epdc_kms *k, struct drm_device *drm, const struct epdc_kms_panel *panel,
		  const struct epdc_screen *screen, void *screen_data);

/*
 * A framebuffer of the GEM objects objs (one plane each format here), as the fb_create callback
 * makes them: for XRGB8888 with its gray copy (S8), allocated now, never in a commit (S29).
 * The framebuffer or an ERR_PTR. Exported for the tests, which have GEM objects but no file.
 */
struct drm_framebuffer *epdc_kms_fb_create(struct drm_device *drm,
					   const struct drm_mode_fb_cmd2 *cmd,
					   struct drm_gem_object **objs);

#endif
