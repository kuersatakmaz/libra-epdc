/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Copyright (C) 2026 Kuersat Akmaz
 *
 * epdc_region: a set of panel pixels as disjoint rectangles - adding without overlap, cutting out.
 * Pure, fixed size (no allocation). Tested by tests/epdc_region_test.c.
 */
#ifndef EPDC_REGION_H
#define EPDC_REGION_H

#include <linux/types.h>

#include "epdc_rect.h"

#define EPDC_REGION_MAX 64

struct epdc_region {
	struct epdc_rect r[EPDC_REGION_MAX];	/* disjoint, none empty */
	u32 n;
};

static inline void epdc_region_clear(struct epdc_region *reg)
{
	reg->n = 0;
}

/* r's pixels that reg does not hold yet, as disjoint rectangles; false when there is no room */
bool epdc_region_add(struct epdc_region *reg, struct epdc_rect r);

/*
 * r's pixels into reg as epdc_region_add(); when there is no room, reg becomes the one rectangle
 * around all of it and r: more pixels than asked, never fewer (for damage, which is a hint).
 */
void epdc_region_cover(struct epdc_region *reg, struct epdc_rect r);

/* every rectangle of reg replaced by its parts outside cut; false when there is no room */
bool epdc_region_cut(struct epdc_region *reg, struct epdc_rect cut);

/* whether reg holds the pixel x, y */
bool epdc_region_contains(const struct epdc_region *reg, u32 x, u32 y);

/* how many pixels reg holds */
u64 epdc_region_area(const struct epdc_region *reg);

#endif
