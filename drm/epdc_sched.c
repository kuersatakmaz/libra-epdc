// SPDX-License-Identifier: GPL-2.0
/*
 * Copyright (C) 2026 Kuersat Akmaz
 *
 * epdc_sched: the queue of panel updates (epdc_sched.h).
 */
#include <kunit/visibility.h>
#include <linux/bitops.h>
#include <linux/bits.h>
#include <linux/errno.h>
#include <linux/export.h>
#include <linux/string.h>

#include "epdc_sched.h"

#define FOR_INIT	BIT_ULL(0)	/* LUT 0: never handed out */

void epdc_sched_init(struct epdc_sched *s)
{
	memset(s, 0, sizeof(*s));
}
EXPORT_SYMBOL_IF_KUNIT(epdc_sched_init);

bool epdc_part_meets(const struct epdc_part *a, const struct epdc_part *b)
{
	u32 i, k;

	for (i = 0; i < a->want.n; i++)
		for (k = 0; k < b->want.n; k++)
			if (epdc_rect_overlap(epdc_part_rect(a, i), epdc_part_rect(b, k)))
				return true;
	return false;
}
EXPORT_SYMBOL_IF_KUNIT(epdc_part_meets);

static bool meets_part(const struct epdc_job *j, const struct epdc_part *p)
{
	u32 k;

	for (k = 0; k < j->nparts; k++)
		if (epdc_part_meets(&j->part[k], p))
			return true;
	return false;
}

static bool meet(const struct epdc_job *a, const struct epdc_job *b)
{
	u32 k;

	for (k = 0; k < b->nparts; k++)
		if (meets_part(a, &b->part[k]))
			return true;
	return false;
}

static bool same_part(const struct epdc_part *a, const struct epdc_part *b)
{
	return a->mode == b->mode && a->full == b->full && a->halo == b->halo &&
	       a->pulse == b->pulse &&
	       a->want.n == b->want.n &&
	       !memcmp(a->want.r, b->want.r, a->want.n * sizeof(a->want.r[0]));
}

static bool same_request(const struct epdc_job *a, const struct epdc_job *b)
{
	u32 k;

	if (a->nparts != b->nparts || a->temp != b->temp)
		return false;
	for (k = 0; k < a->nparts; k++)
		if (!same_part(&a->part[k], &b->part[k]))
			return false;
	return true;
}

int epdc_sched_add(struct epdc_sched *s, const struct epdc_job *j)
{
	int i, last = -1;

	/* only the last waiting image it meets may take it: nothing overtakes a different one */
	for (i = 0; i < (int)s->nwaiting; i++)
		if (meet(&s->waiting[i], j))
			last = i;
	if (last >= 0 && same_request(&s->waiting[last], j))
		return EPDC_SCHED_JOINED;
	if (s->nwaiting == EPDC_SCHED_WAITING)
		return -ENOSPC;
	s->waiting[s->nwaiting++] = *j;
	return EPDC_SCHED_QUEUED;
}
EXPORT_SYMBOL_IF_KUNIT(epdc_sched_add);

static bool blocked(const struct epdc_sched *s, u32 k)
{
	u32 i;

	for (i = 0; i < EPDC_LUTS; i++)
		if ((s->luts & BIT_ULL(i)) && meets_part(&s->waiting[k], &s->running[i]))
			return true;
	for (i = 0; i < k; i++)
		if (meet(&s->waiting[i], &s->waiting[k]))
			return true;
	return false;
}

bool epdc_sched_next(struct epdc_sched *s, struct epdc_job *j, u32 *luts)
{
	u32 k, p, lut;

	for (k = 0; k < s->nwaiting; k++) {
		if (blocked(s, k))
			continue;
		if (hweight64(~(s->luts | FOR_INIT)) < s->waiting[k].nparts)
			return false; /* no LUTs: nothing behind it either, the order stays */
		*j = s->waiting[k];
		for (p = 0, lut = 1; p < j->nparts; lut++) {
			if (s->luts & BIT_ULL(lut))
				continue;
			luts[p] = lut;
			s->running[lut] = j->part[p++];
			s->luts |= BIT_ULL(lut);
		}
		memmove(&s->waiting[k], &s->waiting[k + 1],
			(s->nwaiting - k - 1) * sizeof(s->waiting[0]));
		s->nwaiting--;
		return true;
	}
	return false;
}
EXPORT_SYMBOL_IF_KUNIT(epdc_sched_next);

const struct epdc_part *epdc_sched_done(struct epdc_sched *s, u32 lut)
{
	if (lut >= EPDC_LUTS || !(s->luts & BIT_ULL(lut)))
		return NULL;
	s->luts &= ~BIT_ULL(lut);
	return &s->running[lut];
}
EXPORT_SYMBOL_IF_KUNIT(epdc_sched_done);

void epdc_sched_requeue(struct epdc_sched *s, const struct epdc_job *j, const u32 *luts)
{
	u32 p;

	for (p = 0; p < j->nparts; p++)
		s->luts &= ~BIT_ULL(luts[p]);
	/* room: it was taken from the queue under the caller's lock just now */
	memmove(&s->waiting[1], &s->waiting[0], s->nwaiting * sizeof(s->waiting[0]));
	s->waiting[0] = *j;
	s->nwaiting++;
}
EXPORT_SYMBOL_IF_KUNIT(epdc_sched_requeue);

bool epdc_sched_waits_in(const struct epdc_sched *s, struct epdc_rect r)
{
	u32 i, k, n;

	for (i = 0; i < s->nwaiting; i++)
		for (k = 0; k < s->waiting[i].nparts; k++) {
			const struct epdc_part *p = &s->waiting[i].part[k];

			for (n = 0; n < p->want.n; n++)
				if (epdc_rect_overlap(epdc_part_rect(p, n), r))
					return true;
		}
	return false;
}
EXPORT_SYMBOL_IF_KUNIT(epdc_sched_waits_in);

bool epdc_sched_idle(const struct epdc_sched *s)
{
	return !s->nwaiting && !s->luts;
}
EXPORT_SYMBOL_IF_KUNIT(epdc_sched_idle);
