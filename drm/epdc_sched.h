/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Copyright (C) 2026 Kuersat Akmaz
 *
 * epdc_sched: the queue of panel updates - which image may start now, on which LUTs.
 *
 * An image's update (struct epdc_job) is at most EPDC_JOB_PARTS parts. A part is the pixels of the
 * image that one waveform drives: one update of the EPDC, one LUT. Which pixel is which LUT's is in
 * the working buffer (epdc_wb); the part's rectangles say where its pixels may be.
 *
 * Rules (docs/interface.md S19, S30 to S32):
 *   - an image starts as a whole or not at all: all its parts in one call, each on its own LUT
 *   - it starts only when none of its parts meets a running part (a pixel is never driven by two
 *     waveforms) or a part of an image waiting before it (images that meet keep their order)
 *   - images that do not meet may run at the same time, in any order
 *   - LUT 0 is the INIT update's (epdc_drv); the queue hands out the lowest free LUTs of 1..63
 *   - an image joins a waiting one only if both ask for exactly the same
 *
 * Pure: no hardware, no allocation, no locking (the caller holds its lock). The structures are
 * large: allocate them, do not put them on the stack. Tested by tests/epdc_sched_test.c.
 */
#ifndef EPDC_SCHED_H
#define EPDC_SCHED_H

#include <linux/types.h>

#include "epdc_rect.h"
#include "epdc_region.h"

#define EPDC_LUTS		64
#define EPDC_SCHED_WAITING	16	/* images that may wait at once */
#define EPDC_JOB_PARTS		2	/* at most: the cleaning and the ordinary changes */

/* the pixels of an image that one waveform drives */
struct epdc_part {
	struct epdc_region want;	/* where it takes its pixels from the target image */
	u32 halo;	/* pixels around each rectangle of want it may drive as well (REAGL: 1) */
	u32 mode;	/* the waveform file's mode */
	bool full;	/* every pixel of want, not only the changed ones */
	bool pulse;	/* S35: no pixel from the image - the pulses owed in want, white -> white */
};

/* the update of an image: its parts start together or all of it waits (S30) */
struct epdc_job {
	struct epdc_part part[EPDC_JOB_PARTS];
	u32 nparts;
	int temp;			/* the temperature range */
};

struct epdc_sched {
	struct epdc_job waiting[EPDC_SCHED_WAITING];
	u32 nwaiting;
	struct epdc_part running[EPDC_LUTS];	/* by LUT */
	u64 luts;				/* bit n: LUT n runs */
};

/*
 * Rectangle i of p with its halo: where the part may drive pixels. Cut at the panel's near edges
 * only (x, y >= 0); the caller cuts it at the far ones where that matters.
 */
static inline struct epdc_rect epdc_part_rect(const struct epdc_part *p, u32 i)
{
	struct epdc_rect r = p->want.r[i];
	u32 dx = r.x < p->halo ? r.x : p->halo, dy = r.y < p->halo ? r.y : p->halo;

	return (struct epdc_rect){ r.x - dx, r.y - dy, r.w + dx + p->halo, r.h + dy + p->halo };
}

/* whether a and b may drive the same pixel */
bool epdc_part_meets(const struct epdc_part *a, const struct epdc_part *b);

void epdc_sched_init(struct epdc_sched *s);

enum epdc_sched_added {
	EPDC_SCHED_QUEUED = 0, /* waits at the end */
	EPDC_SCHED_JOINED = 1, /* the same as the last waiting image it meets: nothing new */
};

/* Queue j: EPDC_SCHED_QUEUED, EPDC_SCHED_JOINED, or -ENOSPC when EPDC_SCHED_WAITING images wait. */
int epdc_sched_add(struct epdc_sched *s, const struct epdc_job *j);

/*
 * The first waiting image that may start now, in order: taken off the queue into *j, each part k
 * marked running on luts[k] (EPDC_JOB_PARTS entries). False when none may start or the LUTs for
 * one are not free.
 */
bool epdc_sched_next(struct epdc_sched *s, struct epdc_job *j, u32 *luts);

/*
 * LUT lut ended: its part, valid until the LUT runs again; NULL if it did not run.
 */
const struct epdc_part *epdc_sched_done(struct epdc_sched *s, u32 lut);

/*
 * The image j that epdc_sched_next() gave out on luts did not start after all: its LUTs are free
 * again, it waits at the front of the queue.
 */
void epdc_sched_requeue(struct epdc_sched *s, const struct epdc_job *j, const u32 *luts);

/* whether a waiting image may drive a pixel of r */
bool epdc_sched_waits_in(const struct epdc_sched *s, struct epdc_rect r);

/* nothing waits, nothing runs */
bool epdc_sched_idle(const struct epdc_sched *s);

#endif
