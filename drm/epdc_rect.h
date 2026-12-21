/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Copyright (C) 2026 Kuersat Akmaz
 *
 * epdc_rect: rectangles of the panel (native, unturned pixels). Pure value functions.
 * Tested by tests/epdc_rect_test.c.
 */
#ifndef EPDC_RECT_H
#define EPDC_RECT_H

#include <linux/types.h>

struct epdc_rect {
	u32 x, y, w, h;
};

static inline bool epdc_rect_empty(struct epdc_rect r)
{
	return r.w == 0 || r.h == 0;
}

/* whether a and b share a pixel (touching edges do not) */
static inline bool epdc_rect_overlap(struct epdc_rect a, struct epdc_rect b)
{
	return !epdc_rect_empty(a) && !epdc_rect_empty(b) &&
	       a.x < b.x + b.w && b.x < a.x + a.w && a.y < b.y + b.h && b.y < a.y + a.h;
}

/* whether p lies in r */
static inline bool epdc_rect_contains(struct epdc_rect r, u32 x, u32 y)
{
	return x >= r.x && x < r.x + r.w && y >= r.y && y < r.y + r.h;
}

/* r and n pixels around it, inside a panel of pw x ph */
static inline struct epdc_rect epdc_rect_grow(struct epdc_rect r, u32 n, u32 pw, u32 ph)
{
	u32 x0 = r.x > n ? r.x - n : 0, y0 = r.y > n ? r.y - n : 0;
	u32 x1 = r.x + r.w + n < pw ? r.x + r.w + n : pw,
	    y1 = r.y + r.h + n < ph ? r.y + r.h + n : ph;

	return (struct epdc_rect){ x0, y0, x1 - x0, y1 - y0 };
}

/* the smallest rectangle around a and b (an empty one adds nothing) */
static inline struct epdc_rect epdc_rect_union(struct epdc_rect a, struct epdc_rect b)
{
	u32 x1, y1;
	struct epdc_rect u;

	if (epdc_rect_empty(a))
		return b;
	if (epdc_rect_empty(b))
		return a;
	u.x = a.x < b.x ? a.x : b.x;
	u.y = a.y < b.y ? a.y : b.y;
	x1 = a.x + a.w > b.x + b.w ? a.x + a.w : b.x + b.w;
	y1 = a.y + a.h > b.y + b.h ? a.y + a.h : b.y + b.h;
	u.w = x1 - u.x;
	u.h = y1 - u.y;
	return u;
}

/* the pixels a and b share (empty: w = h = 0) */
static inline struct epdc_rect epdc_rect_intersect(struct epdc_rect a, struct epdc_rect b)
{
	u32 x0 = a.x > b.x ? a.x : b.x, y0 = a.y > b.y ? a.y : b.y;
	u32 x1 = a.x + a.w < b.x + b.w ? a.x + a.w : b.x + b.w;
	u32 y1 = a.y + a.h < b.y + b.h ? a.y + a.h : b.y + b.h;

	if (x1 <= x0 || y1 <= y0)
		return (struct epdc_rect){ 0, 0, 0, 0 };
	return (struct epdc_rect){ x0, y0, x1 - x0, y1 - y0 };
}

#endif
