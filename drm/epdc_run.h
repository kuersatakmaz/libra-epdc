/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Copyright (C) 2026 Kuersat Akmaz
 *
 * epdc_run: epdc_engine at work - its lock, the worker that plans and starts updates, the
 * interrupt that ends them, the watchdog for ends that never came (S27), finishing (S24). It is
 * the screen epdc_kms shows on (epdc_run_screen) and gives the engine the hardware (epdc_hw,
 * epdc_power). It decides nothing itself.
 *
 * Locking (S17: a commit never waits for the panel): run->screen guards what epdc_kms draws -
 * the image drawn and what changed since the engine took it; the screen's begin takes it, show
 * releases it. run->lock guards the engine; the worker takes the drawn changes over (a copy of
 * the damage, under both locks) and then plans and starts updates under run->lock alone. The
 * worker is a thread of its own above normal priority (S33): one run at a time, and between a
 * commit and its start on the panel no program's computing comes first. A commit itself needs
 * run->screen only, never run->lock. No unit test: tested in a full-system emulator
 * (docs/testing.md).
 */
#ifndef EPDC_RUN_H
#define EPDC_RUN_H

#include <linux/atomic.h>
#include <linux/interrupt.h>
#include <linux/kthread.h>
#include <linux/ktime.h>
#include <linux/mutex.h>
#include <linux/wait.h>
#include <linux/workqueue.h>

#include "epdc_engine.h"
#include "epdc_hw.h"
#include "epdc_kms.h"
#include "epdc_power.h"

struct epdc_run {
	struct device *dev;
	int irq;			/* the EPDC's, to wait for its handler */
	struct mutex lock;		/* the engine */
	struct epdc_engine *e;
	struct mutex screen;		/* what epdc_kms draws, until the engine takes it */
	u8 *drawn;			/* the image epdc_kms composes (native, w per line) */
	struct epdc_region changed;	/* drawn against what the engine has */
	struct epdc_rect photos[EPDC_POLICY_RECTS];
	u32 nphotos;
	bool stay, fresh;		/* fresh: something to take over */
	struct epdc_hw *hw;
	struct epdc_power *power;
	struct kthread_worker *worker;	/* the panel's work, above normal priority */
	struct kthread_work kick, ended;
	struct kthread_delayed_work stall;
	wait_queue_head_t idle_wq;
	atomic64_t done; /* LUTs the interrupt saw end, not yet given to the engine */
	bool idle;			/* the engine is idle (under lock; read for waiting) */
	bool halted;			/* suspended: nothing starts */
	bool irq_on;			/* run->irq is enabled (under lock) */
	atomic_t underruns;
	/*
	 * S34: from an image that meets an idle panel to its first update at the EPDC, and how
	 * long the supply took to come on for it (meanwhile the driver works, S33)
	 */
	ktime_t shown;			/* the first image drawn since the engine took one */
	ktime_t since;			/* ... of the image being timed */
	bool timing;
	u32 ons;			/* how often the supply had come on before it */
	u32 start_us, start_supply_us;	/* the last such image */
	u32 start_max_us, start_max_supply_us;	/* the slowest */
	bool no_dwell;			/* debugfs epdc_no_dwell: S35 off, to measure on a device */
};

extern const struct epdc_screen epdc_run_screen;	/* data: the struct epdc_run */

/*
 * The engine for a w x h panel showing white with the working buffer wb (its cached copy shadow)
 * idle white, the waveform wi, the panel's measured data dwell (S35; NULL: none). 0 or -ENOMEM.
 */
int epdc_run_init(struct epdc_run *run, struct device *dev, struct epdc_hw *hw,
		  struct epdc_power *power, int irq, u32 w, u32 h, u16 *wb, u16 *shadow,
		  const struct epdc_wave_info *wi, const struct epdc_dwell *dwell);
void epdc_run_fini(struct epdc_run *run);

/* enable the EPDC interrupt once setup is ready for updates */
void epdc_run_start(struct epdc_run *run);

/* the EPDC's interrupt (data: the struct epdc_run) */
irqreturn_t epdc_run_irq(int irq, void *data);

/*
 * S24: the image of the last commit on the panel, then halted and the panel off - no update of
 * its own (the standby between two pages stays calm); waits at most timeout_ms. 0, or -ETIMEDOUT
 * (then the panel is halted and off all the same).
 */
int epdc_run_finish_and_halt(struct epdc_run *run, unsigned int timeout_ms);

/* suspended: nothing starts until epdc_run_resume(), which sets the EPDC up anew (S25) */
void epdc_run_halt(struct epdc_run *run);
void epdc_run_resume(struct epdc_run *run);

#endif
