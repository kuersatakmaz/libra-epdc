// SPDX-License-Identifier: GPL-2.0
/*
 * Copyright (C) 2026 Kuersat Akmaz
 *
 * epdc_debugfs: the driver's state for people and tests (epdc_debugfs.h).
 */
#include <drm/drm_debugfs.h>
#include <drm/drm_device.h>
#include <drm/drm_drv.h>
#include <linux/debugfs.h>
#include <linux/jiffies.h>
#include <linux/seq_file.h>
#include <linux/wait.h>

#include "epdc_debugfs.h"

static struct epdc_run *run_of(struct seq_file *m)
{
	return ((struct drm_debugfs_entry *)m->private)->file.data;
}

/* the engine is there while the device is: not after it was removed */
static bool enter(struct seq_file *m, int *idx)
{
	return drm_dev_enter(((struct drm_debugfs_entry *)m->private)->dev, idx);
}

static int state(struct seq_file *m, void *unused)
{
	struct epdc_run *run = run_of(m);
	struct epdc_engine *e;
	int celsius, idx;

	if (!enter(m, &idx))
		return -ENODEV;
	e = run->e;
	mutex_lock(&run->lock);
	epdc_power_temperature(run->power, &celsius);
	seq_printf(m, "power: %s\n", epdc_power_is_on(run->power) ? "on" : "off");
	seq_printf(m, "temperature: %d C, range %u\n", celsius, e->temp);
	seq_printf(m, "running LUTs: 0x%016llx\n", e->sched.luts);
	seq_printf(m, "waiting updates: %u\n", e->sched.nwaiting);
	seq_printf(m, "damage not planned: %u rectangles%s\n", e->damage.n,
		   e->stay ? ", stay" : "");
	seq_printf(m, "halted: %s\n", run->halted ? "yes" : "no");
	mutex_unlock(&run->lock);
	drm_dev_exit(idx);
	return 0;
}

static int counters(struct seq_file *m, void *unused)
{
	struct epdc_run *run = run_of(m);
	const struct epdc_engine_counters *n;
	const struct epdc_hw *h = run->hw;
	int idx;

	if (!enter(m, &idx))
		return -ENODEV;
	n = &run->e->n;
	mutex_lock(&run->lock);
	seq_printf(m, "images: %u\nplanned: %u\nupdates: %u\ncleanings: %u\nunchanged: %u\n",
		   n->images, n->planned, n->updates, n->cleanings, n->unchanged);
	seq_printf(m, "pulses: %u\n", n->pulses);	/* S35 */
	seq_printf(m, "lost: %u\n", n->lost);
	seq_printf(m, "power failed: %u\ntemperature failed: %u\nunderruns: %u\n", n->power_failed,
		   n->temp_failed, atomic_read(&run->underruns));
	seq_printf(m, "handovers: %u WB_CMPLT, %u WB_BUSY ended, %u timed out, ",
		   h->handoffs[EPDC_HW_WB_COMPLETE], h->handoffs[EPDC_HW_WB_BUSY_ENDED],
		   h->handoffs[EPDC_HW_TIMED_OUT]);
	seq_printf(m, "%u LUT ended, %u LUT started; longest %u us\n",
		   h->handoffs[EPDC_HW_LUT_ENDED], h->handoffs[EPDC_HW_LUT_STARTED],
		   h->handoff_max_us);
	/* S34: from an image that met an idle panel to its first update at the EPDC */
	seq_printf(m, "last start us: %u\nlast start supply us: %u\n", run->start_us,
		   run->start_supply_us);
	seq_printf(m, "longest start us: %u\nlongest start supply us: %u\n", run->start_max_us,
		   run->start_max_supply_us);
	mutex_unlock(&run->lock);
	drm_dev_exit(idx);
	return 0;
}

/* for tests: reading waits until the panel is idle, at most 30 s */
static int wait_idle(struct seq_file *m, void *unused)
{
	struct drm_device *dev = ((struct drm_debugfs_entry *)m->private)->dev;
	struct epdc_run *run = run_of(m);
	long left;

	if (drm_dev_is_unplugged(dev))
		return -ENODEV;
	left = wait_event_interruptible_timeout(run->idle_wq,
						READ_ONCE(run->idle) || READ_ONCE(run->halted) ||
						drm_dev_is_unplugged(dev),
						30 * HZ);
	if (drm_dev_is_unplugged(dev))
		return -ENODEV;
	seq_puts(m, left > 0 && READ_ONCE(run->idle) ? "idle\n" : "busy\n");
	return 0;
}

void epdc_debugfs_init(struct drm_device *drm, struct epdc_run *run)
{
	drm_debugfs_add_file(drm, "epdc_state", state, run);
	drm_debugfs_add_file(drm, "epdc_counters", counters, run);
	drm_debugfs_add_file(drm, "epdc_idle", wait_idle, run);
	/* for measuring on a device: Y switches S35 off */
	debugfs_create_bool("epdc_no_dwell", 0600, drm->debugfs_root, &run->no_dwell);
}
