// SPDX-License-Identifier: GPL-2.0
/*
 * Copyright (C) 2026 Kuersat Akmaz
 *
 * epdc_policy: which panel updates show a new target image (epdc_policy.h).
 *
 * The panel shows 16 gray levels: a pixel changes when its level (the upper four bits) does; a
 * difference below that drives nothing and is not looked at.
 */
#include <kunit/visibility.h>
#include <linux/errno.h>
#include <linux/export.h>
#include <linux/math.h>
#include <linux/minmax.h>
#include <linux/slab.h>
#include <linux/string.h>

#include "epdc_dwell.h"
#include "epdc_policy.h"
#include "epdc_wave.h"

static bool level_changed(const struct epdc_frame *f, u32 x, u32 y)
{
	u32 i = y * f->w + x;

	return f->before[i] >> 4 != f->target[i] >> 4;
}

static struct epdc_rect on_panel(const struct epdc_frame *f, struct epdc_rect r)
{
	return epdc_rect_intersect(r, (struct epdc_rect){ 0, 0, f->w, f->h });
}

static struct epdc_rect cell_rect(const struct epdc_policy *p, u32 cx, u32 cy)
{
	u32 x = cx * EPDC_POLICY_CELL, y = cy * EPDC_POLICY_CELL;

	return (struct epdc_rect){ x, y, min(EPDC_POLICY_CELL, p->w - x),
				   min(EPDC_POLICY_CELL, p->h - y) };
}

/* the cells in which a level changes, looked for in the damage only; how many */
static u32 mark(const struct epdc_frame *f, struct epdc_policy *p)
{
	u32 d, x, y, n = 0;

	memset(p->hit, 0, p->cw * p->ch);
	for (d = 0; d < f->ndamage; d++) {
		struct epdc_rect r = on_panel(f, f->damage[d]);

		for (y = r.y; y < r.y + r.h; y++)
			for (x = r.x; x < r.x + r.w; x++) {
				u32 cell = y / EPDC_POLICY_CELL * p->cw + x / EPDC_POLICY_CELL;
				u8 *hit = &p->hit[cell];

				if (*hit || !level_changed(f, x, y))
					continue;
				*hit = 1;
				n++;
			}
	}
	return n;
}

/* whether a level changes in r: looked for in the changed cells only */
static bool changes_in(const struct epdc_frame *f, const struct epdc_policy *p, struct epdc_rect r)
{
	u32 cx, cy, x, y;

	if (epdc_rect_empty(r))
		return false;
	for (cy = r.y / EPDC_POLICY_CELL; cy <= (r.y + r.h - 1) / EPDC_POLICY_CELL; cy++)
		for (cx = r.x / EPDC_POLICY_CELL; cx <= (r.x + r.w - 1) / EPDC_POLICY_CELL; cx++) {
			struct epdc_rect c = epdc_rect_intersect(cell_rect(p, cx, cy), r);

			if (!p->hit[cy * p->cw + cx])
				continue;
			for (y = c.y; y < c.y + c.h; y++)
				for (x = c.x; x < c.x + c.w; x++)
					if (level_changed(f, x, y))
						return true;
		}
	return false;
}

/*
 * rule: a photo plane of the target whose levels change. Not one that only was there (until S35
 * it was): where a picture leaves for white, a cleaning leaves it on the white as a shadow of its
 * own - grays 1 % brighter, black 0.5 % darker than the white around, measured on the device -
 * and the ordinary update with S35 next to nothing.
 */
static bool add_photos(const struct epdc_rect *photos, u32 n, const struct epdc_frame *f,
		       struct epdc_policy *p)
{
	u32 i;

	for (i = 0; i < min(n, EPDC_POLICY_RECTS); i++) {
		struct epdc_rect r = on_panel(f, photos[i]);

		if (changes_in(f, p, r) && !epdc_region_add(&p->clean, r))
			return false;
	}
	return true;
}

static bool rule_picture(const struct epdc_frame *f, struct epdc_policy *p)
{
	return add_photos(f->photos, f->nphotos, f, p);
}

/*
 * No rule for a large dark area turning light (there was one until S35): a cleaning drives the
 * white it finds through black and back, and that white ends brighter than the white it brings
 * back from black - 1.6 % on the device, the shape of the dark area as a shadow. The ordinary
 * update leaves none after a short dwell, and S35 evens out a long one.
 */
const struct epdc_policy_rule epdc_policy_rules[] = {
	{ "picture", rule_picture },
	{ NULL, NULL }
};
EXPORT_SYMBOL_IF_KUNIT(epdc_policy_rules);

/* whether one rectangle of the cleaning region holds all of r */
static bool cleaned(const struct epdc_policy *p, struct epdc_rect r)
{
	u32 i;

	for (i = 0; i < p->clean.n; i++) {
		struct epdc_rect c = p->clean.r[i];

		if (r.x >= c.x && r.y >= c.y && r.x + r.w <= c.x + c.w && r.y + r.h <= c.y + c.h)
			return true;
	}
	return false;
}

/*
 * The changed cells in bands, as pixels, into p->bands: rows less than BAND_GAP apart together.
 * A cell that lies in a cleaning rectangle is the cleaning's. More bands than the region holds
 * (a panel over EPDC_REGION_MAX bands tall): one rectangle around them all - more pixels to look
 * at, none more driven.
 */
static void bands(struct epdc_policy *p)
{
	struct epdc_rect band = { 0, 0, 0, 0 }, all = { 0, 0, 0, 0 };
	u32 cx, cy, last = 0;
	bool fits = true;

	epdc_region_clear(&p->bands);
	for (cy = 0; cy < p->ch; cy++) {
		struct epdc_rect row = { 0, 0, 0, 0 };

		for (cx = 0; cx < p->cw; cx++)
			if (p->hit[cy * p->cw + cx] && !cleaned(p, cell_rect(p, cx, cy)))
				row = epdc_rect_union(row, cell_rect(p, cx, cy));
		if (epdc_rect_empty(row))
			continue;
		if (!epdc_rect_empty(band) && cy - last > EPDC_POLICY_BAND_GAP) {
			fits = fits && epdc_region_add(&p->bands, band);
			band = (struct epdc_rect){ 0, 0, 0, 0 };
		}
		band = epdc_rect_union(band, row);
		all = epdc_rect_union(all, row);
		last = cy;
	}
	if (epdc_rect_empty(band))
		return;
	if (fits && epdc_region_add(&p->bands, band))
		return;
	epdc_region_clear(&p->bands);
	epdc_region_add(&p->bands, all);
}

/* the cleaning: GC16, every pixel of the region */
static void add_cleaning(struct epdc_job *job, const struct epdc_region *clean)
{
	struct epdc_part *part = &job->part[job->nparts++];

	part->want = *clean;
	part->halo = 0;
	part->mode = EPDC_WAVE_GC16;
	part->full = true;
	part->pulse = false;
}

/* the ordinary changes: GL16, what changes in the bands, and the REAGL halo around it */
static void add_ordinary(struct epdc_job *job, const struct epdc_region *in)
{
	struct epdc_part *part = &job->part[job->nparts++];

	part->want = *in;
	part->halo = 1;
	part->mode = EPDC_WAVE_GL16;
	part->full = false;
	part->pulse = false;
}

/* one cleaning of r */
static int one(struct epdc_policy *p, struct epdc_rect r, struct epdc_job *job)
{
	epdc_region_clear(&p->clean);
	epdc_region_add(&p->clean, r);
	job->nparts = 0;
	add_cleaning(job, &p->clean);
	return 1;
}

/* when the cleaning region does not fit: one cleaning around every change */
static int around_all(struct epdc_policy *p, struct epdc_job *job)
{
	struct epdc_rect box = { 0, 0, 0, 0 };
	u32 i;

	for (i = 0; i < p->cw * p->ch; i++)
		if (p->hit[i])
			box = epdc_rect_union(box, cell_rect(p, i % p->cw, i / p->cw));
	for (i = 0; i < p->clean.n; i++)
		box = epdc_rect_union(box, p->clean.r[i]);
	return one(p, box, job);
}

/*
 * S35: every update of an image leaves the pixels it takes from black to white owed pulses for
 * their dwell; the pulses themselves leave none.
 */
bool epdc_policy_compensates(const struct epdc_part *part)
{
	return !part->pulse;
}
EXPORT_SYMBOL_IF_KUNIT(epdc_policy_compensates);

/* S35: a cleaning's flash adds to that (epdc_dwell.h) */
bool epdc_policy_flashes(const struct epdc_part *part)
{
	return part->full && part->mode == EPDC_WAVE_GC16;
}
EXPORT_SYMBOL_IF_KUNIT(epdc_policy_flashes);

/* GL16's table 1: white -> white, three frames late in the update, no flash (epdc_dwell.h) */
void epdc_policy_pulse(const struct epdc_region *where, struct epdc_job *job)
{
	job->nparts = 0;
	add_ordinary(job, where);
	job->part[0].halo = 0;
	job->part[0].pulse = true;
}
EXPORT_SYMBOL_IF_KUNIT(epdc_policy_pulse);

int epdc_policy_init(struct epdc_policy *p, u32 w, u32 h)
{
	memset(p, 0, sizeof(*p));
	p->w = w;
	p->h = h;
	p->cw = DIV_ROUND_UP(w, EPDC_POLICY_CELL);
	p->ch = DIV_ROUND_UP(h, EPDC_POLICY_CELL);
	p->hit = kcalloc(p->cw, p->ch, GFP_KERNEL);
	return p->hit ? 0 : -ENOMEM;
}
EXPORT_SYMBOL_IF_KUNIT(epdc_policy_init);

void epdc_policy_fini(struct epdc_policy *p)
{
	kfree(p->hit);
	p->hit = NULL;
}
EXPORT_SYMBOL_IF_KUNIT(epdc_policy_fini);

int epdc_policy_plan(struct epdc_policy *p, const struct epdc_frame *f, struct epdc_job *job)
{
	const struct epdc_policy_rule *rule;

	if (f->stay)
		return one(p, (struct epdc_rect){ 0, 0, p->w, p->h }, job);
	if (!mark(f, p))
		return 0;
	epdc_region_clear(&p->clean);
	for (rule = epdc_policy_rules; rule->add; rule++)
		if (!rule->add(f, p))
			return around_all(p, job);
	bands(p);
	job->nparts = 0;
	if (p->clean.n)
		add_cleaning(job, &p->clean);
	if (p->bands.n)
		add_ordinary(job, &p->bands);
	return 1;
}
EXPORT_SYMBOL_IF_KUNIT(epdc_policy_plan);
