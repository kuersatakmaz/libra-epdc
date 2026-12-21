// SPDX-License-Identifier: GPL-2.0
/*
 * Copyright (C) 2026 Kuersat Akmaz
 *
 * epdc_region: a set of panel pixels as disjoint rectangles (epdc_region.h). Works in place: the
 * kernel's stack holds only the four parts of one cut.
 */
#include <kunit/visibility.h>
#include <linux/export.h>

#include "epdc_region.h"

/* the parts of r outside cut: at most 4, disjoint, none empty; how many */
static u32 without(struct epdc_rect r, struct epdc_rect cut, struct epdc_rect parts[4])
{
	struct epdc_rect c = epdc_rect_intersect(r, cut), p[4];
	u32 i, n = 0;

	p[0] = (struct epdc_rect){ r.x, r.y, r.w, c.y - r.y }; /* above */
	p[1] = (struct epdc_rect){ r.x, c.y + c.h, r.w, r.y + r.h - (c.y + c.h) }; /* below */
	p[2] = (struct epdc_rect){ r.x, c.y, c.x - r.x, c.h }; /* left */
	p[3] = (struct epdc_rect){ c.x + c.w, c.y, r.x + r.w - (c.x + c.w), c.h }; /* right */
	for (i = 0; i < 4; i++)
		if (!epdc_rect_empty(p[i]))
			parts[n++] = p[i];
	return n;
}

/*
 * Cut every rectangle of reg->r[from..] that overlaps cut into its parts outside it (at the end).
 * False when there is no room.
 */
static bool cut_from(struct epdc_region *reg, u32 from, struct epdc_rect cut)
{
	struct epdc_rect parts[4];
	u32 i = from, n, k;

	while (i < reg->n) {
		if (!epdc_rect_overlap(reg->r[i], cut)) {
			i++;
			continue;
		}
		n = without(reg->r[i], cut, parts);
		reg->r[i] = reg->r[--reg->n]; /* this one goes; the last takes its place */
		if (reg->n + n > EPDC_REGION_MAX)
			return false;
		for (k = 0; k < n; k++)
			reg->r[reg->n++] = parts[k]; /* outside cut: not looked at again for it */
	}
	return true;
}

bool epdc_region_add(struct epdc_region *reg, struct epdc_rect r)
{
	u32 n0 = reg->n, k;

	if (epdc_rect_empty(r))
		return true;
	if (reg->n == EPDC_REGION_MAX)
		return false;
	reg->r[reg->n++] = r;
	for (k = 0; k < n0; k++)		/* the pieces of r, cut by what was there */
		if (!cut_from(reg, n0, reg->r[k])) {
			reg->n = n0;
			return false;
		}
	return true;
}
EXPORT_SYMBOL_IF_KUNIT(epdc_region_add);

void epdc_region_cover(struct epdc_region *reg, struct epdc_rect r)
{
	u32 i;

	if (epdc_region_add(reg, r))
		return;
	for (i = 0; i < reg->n; i++)
		r = epdc_rect_union(r, reg->r[i]);
	reg->r[0] = r;
	reg->n = 1;
}
EXPORT_SYMBOL_IF_KUNIT(epdc_region_cover);

bool epdc_region_cut(struct epdc_region *reg, struct epdc_rect cut)
{
	struct epdc_rect parts[4];
	u32 i, final_n = reg->n;

	for (i = 0; i < reg->n; i++) {
		if (!epdc_rect_overlap(reg->r[i], cut))
			continue;
		final_n = final_n - 1 + without(reg->r[i], cut, parts);
	}
	if (final_n > EPDC_REGION_MAX)
		return false;

	/* shrink or drop rects first so reg->n never exceeds final_n transiently */
	i = 0;
	while (i < reg->n) {
		u32 n;

		if (!epdc_rect_overlap(reg->r[i], cut)) {
			i++;
			continue;
		}
		n = without(reg->r[i], cut, parts);
		if (n == 0) {
			reg->r[i] = reg->r[--reg->n];
		} else if (n == 1) {
			reg->r[i] = parts[0];
			i++;
		} else {
			i++;
		}
	}
	return cut_from(reg, 0, cut);
}
EXPORT_SYMBOL_IF_KUNIT(epdc_region_cut);

bool epdc_region_contains(const struct epdc_region *reg, u32 x, u32 y)
{
	u32 i;

	for (i = 0; i < reg->n; i++)
		if (epdc_rect_contains(reg->r[i], x, y))
			return true;
	return false;
}
EXPORT_SYMBOL_IF_KUNIT(epdc_region_contains);

u64 epdc_region_area(const struct epdc_region *reg)
{
	u64 a = 0;
	u32 i;

	for (i = 0; i < reg->n; i++)
		a += (u64)reg->r[i].w * reg->r[i].h;
	return a;
}
EXPORT_SYMBOL_IF_KUNIT(epdc_region_area);
