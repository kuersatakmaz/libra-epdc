// SPDX-License-Identifier: GPL-2.0
/*
 * Copyright (C) 2026 Kuersat Akmaz
 *
 * epdc_run: epdc_engine at work (epdc_run.h).
 */
#include <linux/device.h>
#include <linux/interrupt.h>
#include <linux/jiffies.h>
#include <linux/kthread.h>
#include <linux/minmax.h>
#include <linux/module.h>
#include <linux/sched.h>
#include <linux/slab.h>
#include <linux/string.h>
#include <linux/timekeeping.h>

#include "epdc_run.h"

/* the engine's clock (S35): seconds that also pass while the system sleeps; under lock */
static void tell_time(struct epdc_run *run)
{
	run->e->compensate = !READ_ONCE(run->no_dwell);
	epdc_engine_clock(run->e, (u32)ktime_get_boottime_seconds());
}

#define STALL_FIRST	(3 * HZ)	/* the longest waveform takes about 1.2 s (0 deg C) */
#define STALL_AGAIN	HZ
#define WORKER_NICE	(-10)		/* S33: before the programs' computing (nice 0) */

/* ------------------------------------------------------------------------------------------ */
/* the hardware as the engine sees it; called with run->lock held                             */

static void hw_wake(void *data)
{
	struct epdc_run *run = data;

	epdc_power_wake(run->power, run->e->temp);
}

static int hw_power_on(void *data)
{
	struct epdc_run *run = data;

	return epdc_power_on(run->power, run->e->temp);
}

static void hw_idle(void *data)
{
	struct epdc_run *run = data;

	epdc_power_off(run->power); /* V: pwrdown_delay 0, off right after the updates */
}

static int hw_temperature(void *data, int *celsius)
{
	struct epdc_run *run = data;

	return epdc_power_temperature(run->power, celsius);
}

static void hw_submit(void *data, u32 lut, u32 mode, bool full, struct epdc_rect r, int temp)
{
	struct epdc_run *run = data;

	if (run->timing) {		/* S34: the image's first update */
		run->start_us = ktime_us_delta(ktime_get(), run->since);
		run->start_supply_us = run->power->ons != run->ons ? run->power->on_us : 0;
		if (run->start_us > run->start_max_us) {
			run->start_max_us = run->start_us;
			run->start_max_supply_us = run->start_supply_us;
		}
		run->timing = false;
	}
	wmb(); /* the working buffer in memory before the EPDC reads it */
	epdc_hw_submit(run->hw, lut, mode, full, r, temp);
	epdc_hw_handoff(run->hw, lut, &run->done);
	kthread_mod_delayed_work(run->worker, &run->stall, STALL_FIRST);
}

static const struct epdc_engine_hw engine_hw = {
	.wake = hw_wake,
	.power_on = hw_power_on,
	.idle = hw_idle,
	.temperature = hw_temperature,
	.submit = hw_submit,
};

/* ------------------------------------------------------------------------------------------ */

/* what epdc_kms drew since, into the engine (S19: images in between are skipped); under lock */
static void take_drawn(struct epdc_run *run)
{
	struct epdc_engine *e = run->e;
	struct epdc_show s;
	u32 i, y;

	mutex_lock(&run->screen);
	if (run->fresh) {
		/* S34: timed when the panel has nothing to do - else it waits for the panel */
		run->timing = epdc_engine_idle(e);
		run->since = run->shown;
		run->ons = run->power->ons;
		for (i = 0; i < run->changed.n; i++) {
			struct epdc_rect all = { 0, 0, e->w, e->h };
			struct epdc_rect r = epdc_rect_intersect(run->changed.r[i], all);

			for (y = r.y; y < r.y + r.h; y++)
				memcpy(e->next + y * e->w + r.x, run->drawn + y * e->w + r.x, r.w);
		}
		s = (struct epdc_show){ .damage = run->changed.r,
					.ndamage = run->changed.n,
					.photos = run->photos,
					.nphotos = run->nphotos,
					.stay = run->stay };
		epdc_engine_show(e, &s);
		epdc_region_clear(&run->changed);
		run->stay = false;
		run->fresh = false;
	}
	mutex_unlock(&run->screen);
}

/* plan and start what may; under lock */
static void run_engine(struct epdc_run *run)
{
	tell_time(run);
	take_drawn(run);
	if (!run->halted) {
		epdc_engine_run(run->e);
		/* S27: nothing runs whose end would bring the engine back - again in a while */
		if (epdc_engine_stalled(run->e))
			kthread_mod_delayed_work(run->worker, &run->stall, STALL_AGAIN);
	}
	mutex_lock(&run->screen);			/* idle: nothing drawn waits either */
	WRITE_ONCE(run->idle, epdc_engine_idle(run->e) && !run->fresh);
	mutex_unlock(&run->screen);
	if (READ_ONCE(run->idle))
		wake_up_all(&run->idle_wq);
}

static void kick(struct kthread_work *w)
{
	struct epdc_run *run = container_of(w, struct epdc_run, kick);

	mutex_lock(&run->lock);
	run_engine(run);
	mutex_unlock(&run->lock);
}

static void ended(struct kthread_work *w)
{
	struct epdc_run *run = container_of(w, struct epdc_run, ended);

	mutex_lock(&run->lock);
	tell_time(run);
	epdc_engine_done(run->e, atomic64_xchg(&run->done, 0));
	run_engine(run);
	mutex_unlock(&run->lock);
}

/* S27: LUTs whose end never came (a lost interrupt, the EPDC reset by a deep sleep) end here */
static void stall(struct kthread_work *w)
{
	struct epdc_run *run = container_of(w, struct epdc_run, stall.work);
	u32 lost;

	mutex_lock(&run->lock);
	if (run->halted) {
		mutex_unlock(&run->lock);
		return;
	}
	if (run->e->sched.luts && epdc_power_is_on(run->power)) {
		u64 active;

		/*
		 * A LUT is lost when the EPDC does not run it and its end was not seen. In this
		 * order: the EPDC first, then - once a handler on its way is through - what the
		 * interrupt saw. A LUT that ends in between is in one of the two, and no end
		 * arrives later for a LUT ended here (it would end the LUT's next update).
		 */
		active = epdc_hw_active(run->hw);
		synchronize_irq(run->irq);
		active |= atomic64_read(&run->done);
		lost = run->e->n.lost;
		epdc_engine_lost(run->e, active);
		if (run->e->n.lost != lost)
			dev_warn(run->dev, "%u LUT(s) ended without their interrupt\n",
				 run->e->n.lost - lost);
		run_engine(run);
	} else if (epdc_engine_stalled(run->e)) {	/* S27: the supply did not come on */
		run_engine(run);
	}
	if (run->e->sched.luts)
		kthread_mod_delayed_work(run->worker, &run->stall, STALL_AGAIN);
	mutex_unlock(&run->lock);
}

irqreturn_t epdc_run_irq(int irq, void *data)
{
	struct epdc_run *run = data;
	bool underrun;
	u64 done = epdc_hw_ack(run->hw, &underrun);

	if (underrun) {
		atomic_inc(&run->underruns);
		dev_err_ratelimited(run->dev, "TCE underrun - the panel kept running\n");
	}
	if (!done)
		return underrun ? IRQ_HANDLED : IRQ_NONE;
	atomic64_or(done, &run->done);
	kthread_queue_work(run->worker, &run->ended);
	return IRQ_HANDLED;
}

/* ------------------------------------------------------------------------------------------ */
/* the screen epdc_kms shows on                                                               */

static u8 *screen_begin(void *data)
{
	struct epdc_run *run = data;

	mutex_lock(&run->screen);
	return run->drawn;
}

static void screen_show(void *data, const struct epdc_show *s)
{
	struct epdc_run *run = data;
	u32 i;

	for (i = 0; i < s->ndamage; i++)
		epdc_region_cover(&run->changed, s->damage[i]);
	run->nphotos = min(s->nphotos, EPDC_POLICY_RECTS);
	memcpy(run->photos, s->photos, run->nphotos * sizeof(*s->photos));
	run->stay = s->stay;	/* the latest image's, as in the engine (epdc_engine_show) */
	if (!run->fresh)
		run->shown = ktime_get();
	run->fresh = true;
	WRITE_ONCE(run->idle, false);
	mutex_unlock(&run->screen);
	kthread_queue_work(run->worker, &run->kick);
}

const struct epdc_screen epdc_run_screen = { .begin = screen_begin, .show = screen_show };

/* ------------------------------------------------------------------------------------------ */

int epdc_run_init(struct epdc_run *run, struct device *dev, struct epdc_hw *hw,
		  struct epdc_power *power, int irq, u32 w, u32 h, u16 *wb, u16 *shadow,
		  const struct epdc_wave_info *wi, const struct epdc_dwell *dwell)
{
	int ret;

	run->dev = dev;
	run->irq = irq;
	run->hw = hw;
	run->power = power;
	run->idle = true;
	mutex_init(&run->lock);
	mutex_init(&run->screen);
	init_waitqueue_head(&run->idle_wq);
	kthread_init_work(&run->kick, kick);
	kthread_init_work(&run->ended, ended);
	kthread_init_delayed_work(&run->stall, stall);
	atomic64_set(&run->done, 0);
	atomic_set(&run->underruns, 0);
	run->e = kvzalloc_obj(*run->e);
	run->drawn = kvmalloc_array(w, h, GFP_KERNEL);
	if (!run->e || !run->drawn) {
		ret = -ENOMEM;
		goto fail;
	}
	/*
	 * the panel's work in a thread of its own, before the programs' computing (S33): what
	 * comes after a commit is what the user waits for. A commit does not wait for it (S17).
	 */
	run->worker = kthread_run_worker(0, "libra-epdc");
	if (IS_ERR(run->worker)) {
		ret = PTR_ERR(run->worker);
		run->worker = NULL;
		goto fail;
	}
	sched_set_normal(run->worker->task, WORKER_NICE);
	ret = epdc_engine_init(run->e, w, h, wb, shadow, wi, EPDC_POWER_DEFAULT_TEMP, dwell,
			       &engine_hw, run);
	if (ret)
		goto fail;
	memset(run->drawn, 0xff, w * h);		/* white, as the panel after INIT */
	return 0;

fail:
	if (run->worker)
		kthread_destroy_worker(run->worker);
	kvfree(run->drawn);
	kvfree(run->e);
	return ret;
}

void epdc_run_fini(struct epdc_run *run)
{
	epdc_run_halt(run);
	kthread_destroy_worker(run->worker);
	epdc_engine_fini(run->e);
	kvfree(run->e);
	kvfree(run->drawn);
}

void epdc_run_start(struct epdc_run *run)
{
	mutex_lock(&run->lock);
	if (!run->irq_on) {
		enable_irq(run->irq);
		run->irq_on = true;
	}
	mutex_unlock(&run->lock);
}

int epdc_run_finish_and_halt(struct epdc_run *run, unsigned int timeout_ms)
{
	int ret = 0;

	mutex_lock(&run->lock);
	run_engine(run);
	mutex_unlock(&run->lock);
	if (!wait_event_timeout(run->idle_wq, READ_ONCE(run->idle) || READ_ONCE(run->halted),
				msecs_to_jiffies(timeout_ms))) {
		dev_warn(run->dev, "the panel did not finish its updates in %u ms\n", timeout_ms);
		ret = -ETIMEDOUT;
	}
	epdc_run_halt(run);
	return ret;
}

void epdc_run_halt(struct epdc_run *run)
{
	bool disable_now;

	mutex_lock(&run->lock);
	if (run->halted) {
		mutex_unlock(&run->lock);
		return;
	}
	WRITE_ONCE(run->halted, true);
	disable_now = run->irq_on;
	run->irq_on = false;
	mutex_unlock(&run->lock);

	wake_up_all(&run->idle_wq);
	/* mask the IRQ before cancelling ended and cutting clocks so no handler reads dead regs */
	if (disable_now)
		disable_irq(run->irq);
	kthread_cancel_work_sync(&run->kick);
	kthread_cancel_delayed_work_sync(&run->stall);
	kthread_cancel_work_sync(&run->ended);

	mutex_lock(&run->lock);
	if (run->e->sched.luts) {		/* cut off by the power: they end here */
		epdc_engine_lost(run->e, 0);
		dev_warn(run->dev, "updates still ran when the panel went off\n");
	}
	epdc_power_off(run->power);
	atomic64_set(&run->done, 0);
	mutex_unlock(&run->lock);
}

void epdc_run_resume(struct epdc_run *run)
{
	mutex_lock(&run->lock);
	if (!epdc_power_clocks(run->power, true)) {
		/* V: the registers anew after deep sleep */
		if (epdc_hw_init_settings(run->hw, run->e->temp))
			dev_err(run->dev, "the EPDC stays in its reset\n");
		epdc_power_clocks(run->power, false);
	}
	WRITE_ONCE(run->halted, false);
	if (!run->irq_on) {
		enable_irq(run->irq);
		run->irq_on = true;
	}
	mutex_unlock(&run->lock);
	kthread_queue_work(run->worker, &run->kick);
}
