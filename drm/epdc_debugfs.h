/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Copyright (C) 2026 Kuersat Akmaz
 *
 * epdc_debugfs: the driver's state for people and tests, under /sys/kernel/debug/dri/<n>/
 * (docs/interface.md section 9; not a stable interface):
 *   epdc_state     power, temperature and range, running LUTs, waiting updates, damage not planned
 *   epdc_counters  images, updates, cleanings, ... (S27), the handovers of the working buffer
 *   epdc_idle      reading waits (at most 30 s) until the panel has nothing to do: "idle" or "busy"
 *   epdc_no_dwell  Y switches the compensation for the dwell off (S35), to measure on a device
 */
#ifndef EPDC_DEBUGFS_H
#define EPDC_DEBUGFS_H

#include <drm/drm_device.h>

#include "epdc_run.h"

/* the files for drm, before it is registered */
void epdc_debugfs_init(struct drm_device *drm, struct epdc_run *run);

#endif
