/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Copyright (C) 2026 Kuersat Akmaz
 *
 * epdc_power: the panel's supply, clocks, XON, VCOM and temperature, in the vendor's order
 * (docs/hardware.md, sections 1, 4 and 6): V3P3, XON high, 1 ms, clocks and the
 * EPDC's clock gate, VCOM from the waveform's voltage data, DISPLAY, VCOM on, the temperature;
 * off the other way round, XON low 2.75 s later.
 *
 * The supply takes its time to come on (the regulators' pauses and their power-good), most of it
 * waiting: epdc_power_wake() starts it in a thread of its own, so that the driver can work
 * meanwhile (docs/interface.md S33); epdc_power_on() waits until it is on. The order and the
 * pauses of the sequence are the same either way. Callers may come from any thread.
 *
 * Needs the device's regulators, clocks and thermal zone: no unit test, tested in a full-system
 * emulator (docs/testing.md).
 */
#ifndef EPDC_POWER_H
#define EPDC_POWER_H

#include <linux/mutex.h>
#include <linux/types.h>
#include <linux/workqueue.h>

#include "epdc_hw.h"

#define EPDC_POWER_DEFAULT_TEMP 20 /* deg C until the panel's is read (vendor: DEFAULT_TEMP) */

struct clk;
struct device;
struct gpio_desc;
struct regulator;

struct epdc_power {
	struct device *dev;
	struct epdc_hw *hw;
	struct clk *axi, *pix;
	struct regulator *v3p3, *display, *vcom;
	struct gpio_desc *xon;			/* optional */
	struct delayed_work xon_off;
	const char *tz_name;			/* the e-ink PMIC's thermal zone, optional */
	int vcom_nominal;			/* uV, as the device tree sets it */
	const u8 *vcd; /* the waveform's voltage control data, NULL: none */
	u64 vcd_len;
	u32 nt;					/* the waveform's temperature ranges */
	int celsius;				/* the last temperature read */
	int temp_err;				/* ... or why the last reading failed */
	unsigned long temp_at;			/* jiffies of the last reading */
	struct mutex lock;	/* on, off, the temperature: one at a time, from any thread */
	bool on;
	struct work_struct wake;		/* epdc_power_wake(): on, in its own thread */
	u32 wake_range;
	u32 ons;				/* how often it came on */
	u32 on_us;				/* how long that took the last time */
};

/* the resources of dev (devm: clocks "axi", "pix"; supplies v3p3, display, vcom; xon) */
int epdc_power_init(struct epdc_power *p, struct device *dev, struct epdc_hw *hw);
void epdc_power_fini(struct epdc_power *p);

/* spec section 1: the pixel clock at rate (the parent raised as the vendor does). 0 or error */
int epdc_power_pixclock(struct epdc_power *p, unsigned long rate);

/* the EPDC's clocks on or off (for its registers while the panel is off). On: 0 or error */
int epdc_power_clocks(struct epdc_power *p, bool on);

/*
 * spec section 4: the panel on, VCOM for the temperature range given;
 * nothing if it is on. 0 or error
 */
int epdc_power_on(struct epdc_power *p, u32 range);

/* the panel is needed in a moment: epdc_power_on(range) in a thread of its own; never waits */
void epdc_power_wake(struct epdc_power *p, u32 range);

static inline bool epdc_power_is_on(const struct epdc_power *p)
{
	return READ_ONCE(p->on);
}

/* spec section 4: the panel off; nothing if it is off */
void epdc_power_off(struct epdc_power *p);

/*
 * The panel's temperature in deg C: read while the panel is on (the sensor is the e-ink PMIC's),
 * at most once a second; else the last reading, at first 20 deg C. 0, or why the last reading
 * failed (-ENODEV: the device tree names no sensor) - celsius is the last good one then.
 */
int epdc_power_temperature(struct epdc_power *p, int *celsius);

#endif
