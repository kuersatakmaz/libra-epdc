/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Copyright (C) 2026 Kuersat Akmaz
 *
 * epdc_policy: which panel updates show a new target image - rectangle, waveform, pixel
 * participation. The driver's knowledge of the panel's physics (docs/architecture.md); the
 * user interface only says what the content is (EPD_CONTENT, here: the photo planes).
 *
 * An image is one motion (docs/interface.md S30 to S32): at most two parts, each one update of
 * the EPDC, which start together -
 *   - the cleaning: the pixels of the cleaning region, from the rules in epdc_policy_rules[] -
 *     photo planes of the target whose panel levels change. GC16 with full participation, exactly
 *     those rectangles, every pixel once
 *   - the ordinary changes: everything else whose level changes, in bands (changed 16 x 16 cells,
 *     rows less than 8 cells apart belong together). GL16 with partial participation, and a halo
 *     of one pixel for REAGL, which cleans the white pixels beside what it drives. A band may lie
 *     over a cleaning rectangle: the cleaning's pixels are its own (the working buffer says so,
 *     epdc_engine merges the cleaning first)
 *   - stay (the CRTC off, S22): the whole panel GC16 with full participation
 *   - when the cleaning region does not fit (EPDC_REGION_MAX): one cleaning around every change
 * History: the user interface's presenter joined pieces that met and let GC16 win (ordinary changes
 * beside a picture flashed with it); the first version here cut the bands around the cleanings
 * into rectangles, each an update of its own - 16 to 30 for the home screen and the library, which
 * the EPDC takes one by one.
 * The thresholds are chosen by eye on the device, not measured.
 *
 * Deviation from there: a pixel counts as changed when its panel level (the upper four bits)
 * changes, not any bit of it; a difference inside one level drives nothing.
 *
 * Pure: no hardware; the caller allocates the context. Tested by tests/epdc_policy_test.c.
 */
#ifndef EPDC_POLICY_H
#define EPDC_POLICY_H

#include <linux/types.h>

#include "epdc_rect.h"
#include "epdc_region.h"
#include "epdc_sched.h"
#include "uapi/libra_epdc.h"

#define EPDC_POLICY_CELL	16	/* pixels: the panel is looked at in cells of 16 x 16 */
#define EPDC_POLICY_BAND_GAP 8 /* cells: changed rows further apart are separate updates */
/* photo rectangles per picture, at most (S14 may split photo planes around overlays) */
#define EPDC_POLICY_RECTS	EPDC_REGION_MAX

/* a new target image, against what the panel shows */
struct epdc_frame {
	const u8 *before; /* what the panel shows: native pixels, 8-bit gray, w per line */
	const u8 *target;		/* what it is to show */
	u32 w, h;
	const struct epdc_rect
		*damage; /* where target may differ from before; nothing else is looked at */
	u32 ndamage;
	const struct epdc_rect *photos;		/* photo areas (EPD_CONTENT photo) of the target */
	u32 nphotos;
	bool stay;			/* the picture is to stand for long: all of it cleaned */
};

/* the context: the caller's memory, reused for every frame */
struct epdc_policy {
	u32 w, h, cw, ch;		/* panel pixels, cells */
	u8 *hit;			/* per cell: a panel level changes in it (cw * ch bytes) */
	struct epdc_region clean;	/* the cleaning region of the frame */
	struct epdc_region bands;	/* where the ordinary changes are */
};

/* a rule that adds to the cleaning region; false when the region ran out of room */
struct epdc_policy_rule {
	const char *name;
	bool (*add)(const struct epdc_frame *f, struct epdc_policy *p);
};

/* the rules, in order; the list ends with { NULL, NULL } */
extern const struct epdc_policy_rule epdc_policy_rules[];

/* the context for a panel of w x h; 0 or -ENOMEM */
int epdc_policy_init(struct epdc_policy *p, u32 w, u32 h);
void epdc_policy_fini(struct epdc_policy *p);

/*
 * The update for frame f into job (its parts: the cleaning first; the caller sets temp): 1, or 0
 * when nothing changes. job is large: not on the stack.
 */
int epdc_policy_plan(struct epdc_policy *p, const struct epdc_frame *f, struct epdc_job *job);

/* S35: whether the pixels part takes from dark to white are owed pulses for their dwell */
bool epdc_policy_compensates(const struct epdc_part *part);

/* S35: whether part is a cleaning, whose flash adds to what those pixels are owed (epdc_dwell.h) */
bool epdc_policy_flashes(const struct epdc_part *part);

/*
 * S35: the update that gives the pixels of where the pulses they are owed, into job (temp: the
 * caller's)
 */
void epdc_policy_pulse(const struct epdc_region *where, struct epdc_job *job);

#endif
