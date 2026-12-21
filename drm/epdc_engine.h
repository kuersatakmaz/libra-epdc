/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Copyright (C) 2026 Kuersat Akmaz
 *
 * epdc_engine: from images to panel updates. The caller (epdc_kms through epdc_run) writes the next
 * image and says what changed (epdc_engine_show); the engine plans the updates (epdc_policy), keeps
 * them in order (epdc_sched), merges their pixels into the working buffer (epdc_wb) and hands them
 * to the hardware (struct epdc_engine_hw). It holds no hardware knowledge beyond those units: when
 * the supply goes off, how a submit is written and when an update ended are the hardware's.
 *
 * The rules (docs/interface.md):
 *   - an image is one motion (S30 to S32): at most two updates, the cleaning and the ordinary
 *     changes; the pixels of both go into the working buffer first, then the two go to the hardware
 *     one right after the other - or all of the image waits
 *   - showing is fast and never waits for the panel (S17): it only records the damage
 *   - an update takes its pixels from the image of the commits planned before it, never from a
 *     later one: the next image is planned only when no waiting update meets its damage; until
 *     then the damage of further images collects and the images in between are skipped (S19)
 *   - an image that changes no panel level drives nothing (S21)
 *   - stay: the next planning cleans the whole panel (S22: the CRTC off, white)
 *   - the supply comes on while the driver works (S33): it is woken when an image is to start,
 *     and waited for once the image's pixels are in the working buffer
 *   - the supply failing keeps the images waiting: their pixels go back to rest, they start at the
 *     next run (S27), which the caller makes after a while (epdc_engine_stalled())
 *   - the temperature is the supply's sensor's: read at each planning and again once the supply
 *     came on for an image, whose updates run with the range of that reading
 *   - an update whose pixels are all where they are to be needs no LUT: done at once
 *   - a pixel that was dark for long and turns white is owed pulses (S35, epdc_dwell): an update of
 *     the engine's own right after the image's, behind the images that wait
 *
 * Not thread-safe: the caller serializes every call (epdc_run holds its lock). Pure: no hardware,
 * no sleeping. Tested by tests/epdc_engine_test.c.
 */
#ifndef EPDC_ENGINE_H
#define EPDC_ENGINE_H

#include <linux/types.h>

#include "epdc_policy.h"
#include "epdc_rect.h"
#include "epdc_region.h"
#include "epdc_sched.h"
#include "epdc_wave.h"
#include "epdc_wb.h"

struct epdc_dwell;

/*
 * what the engine asks of the hardware; each called with the caller's lock held, none sleeps long
 */
struct epdc_engine_hw {
	/* the panel supply is needed in a moment: it may start coming on; never waits */
	void (*wake)(void *hw);
	/* the panel supply on, waited for; nothing if it is on: 0 or a negative error */
	int (*power_on)(void *hw);
	/* nothing waits, nothing runs: the hardware may take the supply away when it decides */
	void (*idle)(void *hw);
	/* the panel temperature in deg C: 0 or a negative error */
	int (*temperature)(void *hw, int *celsius);
	/*
	 * start an update on LUT lut (1..63): its pixels carry lut in the working buffer and lie in
	 * r, which may hold pixels of other updates as well (S31); temp is the temperature range
	 */
	void (*submit)(void *hw, u32 lut, u32 mode, bool full, struct epdc_rect r, int temp);
};

/* one image: what changed against the image before (the caller wrote it into next) */
struct epdc_show {
	const struct epdc_rect *damage; /* native panel pixels; outside the panel is ignored */
	u32 ndamage;
	const struct epdc_rect
		*photos; /* the image's photo planes (EPD_CONTENT photo), visible part */
	u32 nphotos;
	bool stay; /* the image is to stand for long: clean all of the panel */
};

/* what happened, for the kernel log and debugfs (S27); only counted up */
struct epdc_engine_counters {
	u32 images;		/* images shown */
	u32 planned;		/* ... that changed a panel level, some of them joined (S19) */
	u32 updates;		/* updates handed to the hardware: at most two per planned image */
	u32 cleanings;		/* ... of them GC16 with full participation */
	/* S35: updates of the driver's own, pulses for a dwell in the dark */
	u32 pulses;
	u32 unchanged;		/* parts done without a LUT: nothing to drive */
	u32 lost;		/* LUTs whose end never came */
	u32 power_failed;	/* runs the supply did not come on for */
	u32 temp_failed;	/* temperatures that could not be read: the last range stays */
};

struct epdc_engine {
	u32 w, h;
	u8 *next; /* the next image: the caller writes it, then calls epdc_engine_show() */
	u8 *target;		/* the image the panel shows once every queued update is done */
	struct epdc_rect photos_next[EPDC_POLICY_RECTS];	/* of next */
	u32 nphotos_next;
	struct epdc_region damage;	/* next against target, not planned yet */
	bool stay;
	u32 temp;			/* the temperature range */
	int celsius;			/* the temperature it is the range of */
	const struct epdc_wave_info *wi;
	const struct epdc_engine_hw *hw;
	void *hw_data;
	struct epdc_policy policy;
	struct epdc_sched sched;
	struct epdc_wb wb;
	struct epdc_job job;		/* the image being planned or started */
	/* S35: the pulses after an update, on their way into the queue */
	struct epdc_job after;
	const struct epdc_dwell *dwell;	/* S35: the panel's measured data; NULL: no compensation */
	bool compensate;		/* S35 (on; off to compare on a device) */
	u32 now;			/* S35: seconds (epdc_engine_clock()) */
	u32 kept;			/* S35: when the dark pixels' stamps were last kept */
	struct epdc_rect driven[EPDC_LUTS];	/* by LUT: around the pixels that carry it */
	struct epdc_engine_counters n;
};

/*
 * The engine for a w x h panel that shows white with an idle white working buffer (after INIT).
 * wb, shadow: the working buffer the EPDC reads and its cached copy, w * h words each, the
 * caller's. celsius: the panel's temperature until the first one is read. dwell: what was
 * measured on this type of panel for S35, NULL for one nobody measured (no compensation).
 * 0 or -ENOMEM. The engine struct is large: allocate it.
 */
int epdc_engine_init(struct epdc_engine *e, u32 w, u32 h, u16 *wb, u16 *shadow,
		     const struct epdc_wave_info *wi, int celsius, const struct epdc_dwell *dwell,
		     const struct epdc_engine_hw *hw, void *hw_data);
void epdc_engine_fini(struct epdc_engine *e);

/*
 * S35: the time in seconds, of a clock that also runs while the system sleeps. The caller tells
 * it before it shows, runs or reports an end.
 */
void epdc_engine_clock(struct epdc_engine *e, u32 seconds);

/* the caller wrote next: record what changed (nothing is planned or driven here) */
void epdc_engine_show(struct epdc_engine *e, const struct epdc_show *s);

/* plan what may be planned and start what may start; tell the hardware when all is done */
void epdc_engine_run(struct epdc_engine *e);

/* these LUTs ended (bit n: LUT n): their pixels settle. Run afterwards. */
void epdc_engine_done(struct epdc_engine *e, u64 luts);

/* the watchdog: a LUT the engine thinks running but the hardware not (active) ended unseen */
void epdc_engine_lost(struct epdc_engine *e, u64 active);

/* nothing to plan, nothing waits, nothing runs */
bool epdc_engine_idle(const struct epdc_engine *e);

/*
 * Something waits and nothing runs whose end would run the engine again (the supply did not come
 * on, S27): the caller runs the engine again after a while.
 */
bool epdc_engine_stalled(const struct epdc_engine *e);

#endif
