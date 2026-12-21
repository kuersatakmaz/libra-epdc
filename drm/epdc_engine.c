// SPDX-License-Identifier: GPL-2.0
/*
 * Copyright (C) 2026 Kuersat Akmaz
 *
 * epdc_engine: from images to panel updates (epdc_engine.h).
 */
#include <kunit/visibility.h>
#include <linux/bitops.h>
#include <linux/errno.h>
#include <linux/export.h>
#include <linux/minmax.h>
#include <linux/slab.h>
#include <linux/string.h>

#include "epdc_dwell.h"
#include "epdc_engine.h"

int epdc_engine_init(struct epdc_engine *e, u32 w, u32 h, u16 *wb, u16 *shadow,
		     const struct epdc_wave_info *wi, int celsius, const struct epdc_dwell *dwell,
		     const struct epdc_engine_hw *hw, void *hw_data)
{
	memset(e, 0, sizeof(*e));
	e->w = w;
	e->h = h;
	e->wi = wi;
	e->celsius = celsius;
	e->temp = epdc_wave_range(wi, celsius);
	e->dwell = dwell;
	e->hw = hw;
	e->hw_data = hw_data;
	e->next = kvmalloc(w * h, GFP_KERNEL);
	e->target = kvmalloc(w * h, GFP_KERNEL);
	if (!e->next || !e->target || epdc_policy_init(&e->policy, w, h)) {
		epdc_engine_fini(e);
		return -ENOMEM;
	}
	memset(e->next, 0xff, w * h);
	memset(e->target, 0xff, w * h);
	epdc_sched_init(&e->sched);
	e->wb = (struct epdc_wb){ .wb = wb, .shadow = shadow, .w = w, .h = h };
	/* S35; without the memory for it: no compensation, everything else as ever */
	if (dwell)
		e->wb.mark = kvmalloc_array(w * h, sizeof(*e->wb.mark), GFP_KERNEL);
	e->compensate = true;
	epdc_wb_init(&e->wb);
	return 0;
}
EXPORT_SYMBOL_IF_KUNIT(epdc_engine_init);

void epdc_engine_fini(struct epdc_engine *e)
{
	epdc_policy_fini(&e->policy);
	kvfree(e->next);
	kvfree(e->target);
	kvfree(e->wb.mark);
	e->wb.mark = NULL;
	e->next = NULL;
	e->target = NULL;
}
EXPORT_SYMBOL_IF_KUNIT(epdc_engine_fini);

static struct epdc_rect on_panel(const struct epdc_engine *e, struct epdc_rect r)
{
	return epdc_rect_intersect(r, (struct epdc_rect){ 0, 0, e->w, e->h });
}

/* seconds: well before a stamp runs over (EPDC_DWELL_OLD) */
#define KEEP_EVERY	(4 * 3600)

void epdc_engine_clock(struct epdc_engine *e, u32 seconds)
{
	e->now = seconds;
	if (seconds - e->kept >= KEEP_EVERY) {
		epdc_wb_keep(&e->wb, seconds, seconds - e->kept);
		e->kept = seconds;
	}
}
EXPORT_SYMBOL_IF_KUNIT(epdc_engine_clock);

void epdc_engine_show(struct epdc_engine *e, const struct epdc_show *s)
{
	u32 i;

	for (i = 0; i < s->ndamage; i++)
		epdc_region_cover(&e->damage, on_panel(e, s->damage[i]));
	e->nphotos_next = 0;
	for (i = 0; i < min(s->nphotos, EPDC_POLICY_RECTS); i++) {
		struct epdc_rect r = on_panel(e, s->photos[i]);

		if (!epdc_rect_empty(r))
			e->photos_next[e->nphotos_next++] = r;
	}
	/*
	 * to stay (cleaned whole) is the latest image's: one that replaces an image to stay
	 * before it was planned is shown as any other (a program ended - white, to stay - and
	 * the next drew at once: the next image flashed all of the panel)
	 */
	e->stay = s->stay;
	e->n.images++;
}
EXPORT_SYMBOL_IF_KUNIT(epdc_engine_show);

/* the next image may be planned: no waiting update takes pixels from where it differs (S19) */
static bool may_plan(const struct epdc_engine *e)
{
	u32 i;

	if (!e->damage.n && !e->stay)
		return false;
	for (i = 0; i < e->damage.n; i++)
		if (epdc_sched_waits_in(&e->sched, e->damage.r[i]))
			return false;
	return true;
}

/* false: it could not be read, and the last one stays */
static bool read_temperature(struct epdc_engine *e)
{
	int t;
	bool ok = !e->hw->temperature(e->hw_data, &t);

	if (ok)
		e->celsius = t;
	e->temp = epdc_wave_range(e->wi, e->celsius);
	return ok;
}

/* the next image into its update; then it is the target. False when the queue has no room yet. */
static bool plan(struct epdc_engine *e)
{
	struct epdc_frame f = {
		.before = e->target, .target = e->next, .w = e->w, .h = e->h,
		.damage = e->damage.r, .ndamage = e->damage.n,
		.photos = e->photos_next, .nphotos = e->nphotos_next,
		.stay = e->stay,
	};
	u32 i, y;

	if (e->sched.nwaiting == EPDC_SCHED_WAITING)
		return false;			/* the queue drains first */
	read_temperature(e);	/* for now: the image starts with the reading of then */
	if (epdc_policy_plan(&e->policy, &f, &e->job)) {
		e->job.temp = e->temp;
		epdc_sched_add(&e->sched, &e->job);	/* room: checked above */
		e->n.planned++;
	}
	for (i = 0; i < e->damage.n; i++) {
		struct epdc_rect r = e->damage.r[i];

		for (y = r.y; y < r.y + r.h; y++)
			memcpy(e->target + y * e->w + r.x, e->next + y * e->w + r.x, r.w);
	}
	epdc_region_clear(&e->damage);
	e->stay = false;
	return true;
}

static void add(struct epdc_merge *all, struct epdc_merge m)
{
	all->changed += m.changed;
	all->cleaned += m.cleaned;
	all->busy += m.busy;
	all->box = epdc_rect_union(all->box, m.box);
}

/* the pixels of part p into the working buffer for LUT lut: what it did, and where */
static struct epdc_merge merge(struct epdc_engine *e, const struct epdc_part *p, u32 lut)
{
	struct epdc_merge all = { 0 };
	u32 i;

	if (p->pulse) {			/* S35: nothing from the image */
		for (i = 0; i < p->want.n; i++)
			add(&all, epdc_wb_pulse(&e->wb, p->want.r[i], lut));
		return all;
	}
	for (i = 0; i < p->want.n; i++)
		add(&all, epdc_wb_merge(&e->wb, e->target, p->want.r[i], lut, p->full,
					e->sched.luts));
	/* REAGL, once every rectangle is in: the white pixels beside what the part drives */
	for (i = 0; p->halo && i < p->want.n; i++)
		add(&all, epdc_wb_halo(&e->wb, p->want.r[i], lut, e->sched.luts));
	return all;
}

/* the pixels of part p that carry LUT lut, inside box: at rest where they were */
static void revert(struct epdc_engine *e, const struct epdc_part *p, u32 lut, struct epdc_rect box)
{
	u32 i;

	for (i = 0; i < p->want.n; i++)
		epdc_wb_revert(&e->wb, epdc_rect_intersect(epdc_part_rect(p, i), box), lut);
}

/*
 * Start the images that may start (S30): of each the pixels of every part into the working buffer
 * - the cleaning first, so that its pixels are its own when the ordinary part looks at them - and
 * then the parts to the hardware, one right after the other. The supply is woken before and waited
 * for after the pixels are in (S33): it comes on while the driver works.
 */
static void start(struct epdc_engine *e)
{
	struct epdc_merge m[EPDC_JOB_PARTS];
	struct epdc_job *j = &e->job;
	u32 luts[EPDC_JOB_PARTS], k;
	bool woke = false;

	while (epdc_sched_next(&e->sched, j, luts)) {
		bool any = false;

		if (!woke && !j->part[0].pulse) {
			e->hw->wake(e->hw_data);
			woke = true;
		}
		for (k = 0; k < j->nparts; k++) {
			m[k] = merge(e, &j->part[k], luts[k]);
			any = any || !epdc_rect_empty(m[k].box);
		}
		if (!any) {
			for (k = 0; k < j->nparts; k++) {
				epdc_sched_done(&e->sched, luts[k]);
				e->n.unchanged += !j->part[k].pulse;
			}
			continue;
		}
		if (!woke) {
			e->hw->wake(e->hw_data);
			woke = true;
		}
		if (e->hw->power_on(e->hw_data)) {	/* S27: the image waits for the next run */
			for (k = 0; k < j->nparts; k++)
				revert(e, &j->part[k], luts[k], m[k].box);
			epdc_sched_requeue(&e->sched, j, luts);
			e->n.power_failed++;
			return;
		}
		/*
		 * the sensor reads only while the supply is on: the image starts with the
		 * temperature of now, not with the one of the power-up before
		 */
		e->n.temp_failed += !read_temperature(e);
		j->temp = e->temp;
		for (k = 0; k < j->nparts; k++) {
			const struct epdc_part *p = &j->part[k];

			if (epdc_rect_empty(m[k].box)) {	/* nothing to drive: no LUT */
				epdc_sched_done(&e->sched, luts[k]);
				e->n.unchanged += !p->pulse;
				continue;
			}
			e->driven[luts[k]] = m[k].box;
			if (p->pulse)
				e->n.pulses++;
			else
				e->n.updates++;
			if (p->mode == EPDC_WAVE_GC16 && p->full)
				e->n.cleanings++;
			e->hw->submit(e->hw_data, luts[k], p->mode, p->full, m[k].box, j->temp);
		}
	}
}

void epdc_engine_run(struct epdc_engine *e)
{
	start(e);
	if (may_plan(e) && plan(e))
		start(e);
	if (epdc_engine_idle(e))
		e->hw->idle(e->hw_data);
}
EXPORT_SYMBOL_IF_KUNIT(epdc_engine_run);

void epdc_engine_done(struct epdc_engine *e, u64 luts)
{
	const struct epdc_part *p;
	struct epdc_wb_dose dose = { 0 };
	u32 lut, i, owed;

	for (lut = 0; lut < EPDC_LUTS; lut++) {
		bool leaves;

		if (!(luts & BIT_ULL(lut)))
			continue;
		p = epdc_sched_done(&e->sched, lut);
		if (!p)
			continue;
		/* S35: what its pixels are owed now - for their dwell, or still after a pulse */
		dose.curve = epdc_dwell_curve(e->dwell, e->celsius);
		dose.flash = e->dwell && epdc_policy_flashes(p) ? e->dwell->flash : 0;
		leaves = e->compensate && dose.curve &&
			 (p->pulse || epdc_policy_compensates(p));
		owed = 0;
		for (i = 0; i < p->want.n; i++) {
			epdc_wb_settle(&e->wb,
				       epdc_rect_intersect(p->want.r[i], e->driven[lut]),
				       lut, e->now, leaves ? &dose : NULL, &owed);
			/* halo pixels outside want still settle and pay a pulse, never queue one */
			if (p->halo)
				epdc_wb_settle(&e->wb,
					       epdc_rect_intersect(epdc_part_rect(p, i),
								   e->driven[lut]),
					       lut, e->now, NULL, NULL);
		}
		if (!owed)
			continue;
		/*
		 * the pulses: an update of the driver's own, behind the images that wait (what
		 * they draw dark is owed nothing any more). No room in the queue: the debts stay
		 * with the pixels, and a later pulse there pays them.
		 */
		epdc_policy_pulse(&p->want, &e->after);
		e->after.temp = e->temp;
		epdc_sched_add(&e->sched, &e->after);
	}
}
EXPORT_SYMBOL_IF_KUNIT(epdc_engine_done);

void epdc_engine_lost(struct epdc_engine *e, u64 active)
{
	u64 lost = e->sched.luts & ~active;

	e->n.lost += hweight64(lost);
	epdc_engine_done(e, lost);
}
EXPORT_SYMBOL_IF_KUNIT(epdc_engine_lost);

bool epdc_engine_idle(const struct epdc_engine *e)
{
	return !e->damage.n && !e->stay && epdc_sched_idle(&e->sched);
}
EXPORT_SYMBOL_IF_KUNIT(epdc_engine_idle);

bool epdc_engine_stalled(const struct epdc_engine *e)
{
	return !epdc_engine_idle(e) && !e->sched.luts;
}
EXPORT_SYMBOL_IF_KUNIT(epdc_engine_stalled);
