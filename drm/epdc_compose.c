// SPDX-License-Identifier: GPL-2.0
/*
 * Copyright (C) 2026 Kuersat Akmaz
 *
 * epdc_compose: the planes of a commit into the target image and the content map (epdc_compose.h).
 */
#include <drm/drm_rect.h>
#include <kunit/visibility.h>
#include <linux/export.h>
#include <linux/minmax.h>
#include <linux/string.h>
#include <uapi/drm/drm_mode.h>

#include "epdc_compose.h"

#define COMPOSE_TILE	32

/*
 * Inverse of drm_rect_rotate(), which takes source (x, y) to (y, sw - 1 - x) when turned by 90,
 * to (sw - 1 - x, sh - 1 - y) by 180 and to (sh - 1 - y, x) by 270. 90 and 270 are tiled so
 * column reads stay in L1 cache; 0 copies rows with memcpy.
 */
static void paint(u8 *target, u8 *content, u32 w, const struct epdc_plane *p,
		  const struct drm_rect *r)
{
	const u8 *src = p->src.pixels;
	u32 pitch = p->src.pitch;
	u32 sw = drm_rect_width(&p->src_rect), sh = drm_rect_height(&p->src_rect);
	u32 sx0 = p->src_rect.x1, sy0 = p->src_rect.y1;
	u32 len = r->x2 - r->x1;
	int dx, dy, tx, ty;

	switch (p->rotation & DRM_MODE_ROTATE_MASK) {
	case DRM_MODE_ROTATE_90:
		for (ty = r->y1; ty < r->y2; ty += COMPOSE_TILE) {
			int y_end = min(ty + COMPOSE_TILE, r->y2);

			for (tx = r->x1; tx < r->x2; tx += COMPOSE_TILE) {
				int x_end = min(tx + COMPOSE_TILE, r->x2);

				for (dy = ty; dy < y_end; dy++) {
					u32 x = sx0 + sw - 1 - (dy - p->dst.y1);
					u8 *dst = target + dy * w;

					for (dx = tx; dx < x_end; dx++) {
						u32 y = sy0 + (dx - p->dst.x1);

						dst[dx] = src[y * pitch + x];
					}
				}
			}
		}
		break;
	case DRM_MODE_ROTATE_180:
		for (dy = r->y1; dy < r->y2; dy++) {
			const u8 *row = src + (sy0 + sh - 1 - (dy - p->dst.y1)) * pitch + sx0;
			u8 *dst = target + dy * w;

			for (dx = r->x1; dx < r->x2; dx++)
				dst[dx] = row[sw - 1 - (dx - p->dst.x1)];
		}
		break;
	case DRM_MODE_ROTATE_270:
		for (ty = r->y1; ty < r->y2; ty += COMPOSE_TILE) {
			int y_end = min(ty + COMPOSE_TILE, r->y2);

			for (tx = r->x1; tx < r->x2; tx += COMPOSE_TILE) {
				int x_end = min(tx + COMPOSE_TILE, r->x2);

				for (dy = ty; dy < y_end; dy++) {
					u32 x = sx0 + (dy - p->dst.y1);
					u8 *dst = target + dy * w;

					for (dx = tx; dx < x_end; dx++) {
						u32 y = sy0 + sh - 1 - (dx - p->dst.x1);

						dst[dx] = src[y * pitch + x];
					}
				}
			}
		}
		break;
	default:
		for (dy = r->y1; dy < r->y2; dy++) {
			u32 y = sy0 + (dy - p->dst.y1);
			u32 x = sx0 + (r->x1 - p->dst.x1);

			memcpy(target + dy * w + r->x1, src + y * pitch + x, len);
		}
		break;
	}
	if (content)
		for (dy = r->y1; dy < r->y2; dy++)
			memset(content + dy * w + r->x1, p->content, len);
}

void epdc_compose(u8 *target, u8 *content, u32 w, u32 h, const struct epdc_plane *planes, u32 n,
		  struct drm_rect area)
{
	struct drm_rect panel = DRM_RECT_INIT(0, 0, w, h);
	u32 i;

	if (!drm_rect_intersect(&area, &panel))
		return;
	for (i = 0; i < n; i++) {
		struct drm_rect r = planes[i].dst;

		if (drm_rect_intersect(&r, &area))
			paint(target, content, w, &planes[i], &r);
	}
}
EXPORT_SYMBOL_IF_KUNIT(epdc_compose);

struct drm_rect epdc_compose_damage(const struct epdc_plane *p, struct drm_rect clip)
{
	int sw = drm_rect_width(&p->src_rect), sh = drm_rect_height(&p->src_rect);

	if (!drm_rect_intersect(&clip, &p->src_rect))
		return DRM_RECT_INIT(0, 0, 0, 0);
	drm_rect_translate(&clip, -p->src_rect.x1, -p->src_rect.y1);
	drm_rect_rotate(&clip, sw, sh, p->rotation & DRM_MODE_ROTATE_MASK);
	drm_rect_translate(&clip, p->dst.x1, p->dst.y1);
	if (!drm_rect_intersect(&clip, &p->dst))
		return DRM_RECT_INIT(0, 0, 0, 0);
	return clip;
}
EXPORT_SYMBOL_IF_KUNIT(epdc_compose_damage);
