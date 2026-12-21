// SPDX-License-Identifier: GPL-2.0
/*
 * Copyright (C) 2026 Kuersat Akmaz
 *
 * epdc_power: the panel's supply, clocks, XON, VCOM and temperature (epdc_power.h), step for step
 * as docs/hardware.md section 4 lists the vendor's (V epdc_powerup/epdc_powerdown).
 */
#include <linux/clk.h>
#include <linux/delay.h>
#include <linux/device.h>
#include <linux/gpio/consumer.h>
#include <linux/jiffies.h>
#include <linux/ktime.h>
#include <linux/limits.h>
#include <linux/of.h>
#include <linux/regulator/consumer.h>
#include <linux/thermal.h>

#include "epdc_power.h"
#include "epdc_wave.h"

#define XON_OFF_DELAY_US 2750000	/* V: xon_off_day_delay_us */

static void xon_low(struct work_struct *w)
{
	struct epdc_power *p = container_of(to_delayed_work(w), struct epdc_power, xon_off);

	gpiod_set_value_cansleep(p->xon, 0);
}

static void wake(struct work_struct *w)
{
	struct epdc_power *p = container_of(w, struct epdc_power, wake);

	/* a failure: the caller's own epdc_power_on() says so */
	epdc_power_on(p, READ_ONCE(p->wake_range));
}

int epdc_power_init(struct epdc_power *p, struct device *dev, struct epdc_hw *hw)
{
	p->dev = dev;
	p->hw = hw;
	p->celsius = EPDC_POWER_DEFAULT_TEMP;
	mutex_init(&p->lock);
	INIT_WORK(&p->wake, wake);
	INIT_DELAYED_WORK(&p->xon_off, xon_low);
	p->axi = devm_clk_get(dev, "axi");
	if (IS_ERR(p->axi))
		return dev_err_probe(dev, PTR_ERR(p->axi), "clock axi\n");
	p->pix = devm_clk_get(dev, "pix");
	if (IS_ERR(p->pix))
		return dev_err_probe(dev, PTR_ERR(p->pix), "clock pix\n");
	p->v3p3 = devm_regulator_get(dev, "v3p3");
	if (IS_ERR(p->v3p3))
		return dev_err_probe(dev, PTR_ERR(p->v3p3), "supply v3p3\n");
	p->display = devm_regulator_get(dev, "display");
	if (IS_ERR(p->display))
		return dev_err_probe(dev, PTR_ERR(p->display), "supply display\n");
	p->vcom = devm_regulator_get(dev, "vcom");
	if (IS_ERR(p->vcom))
		return dev_err_probe(dev, PTR_ERR(p->vcom), "supply vcom\n");
	p->vcom_nominal = regulator_get_voltage(p->vcom);
	if (p->vcom_nominal < 0)
		dev_warn(dev, "nominal VCOM unreadable (%d): VCOM stays as set\n", p->vcom_nominal);
	/* the panel's gate driver: high now, low 2.75 s after each power-down */
	p->xon = devm_gpiod_get_optional(dev, "xon", GPIOD_OUT_HIGH);
	if (IS_ERR(p->xon))
		return dev_err_probe(dev, PTR_ERR(p->xon), "xon gpio\n");
	of_property_read_string(dev->of_node, "fsl,epd-thermal-zone", &p->tz_name);
	return 0;
}

void epdc_power_fini(struct epdc_power *p)
{
	epdc_power_off(p);
	/* XON low after its time, as at every power-down (V: xon_off_day_delay_us) - not at once */
	if (p->xon) {
		while (delayed_work_pending(&p->xon_off))
			msleep(20);
		flush_work(&p->xon_off.work);
		gpiod_set_value_cansleep(p->xon, 0);
	}
}

int epdc_power_pixclock(struct epdc_power *p, unsigned long want)
{
	long rounded;
	unsigned long rate;
	int ret;

	ret = clk_prepare_enable(p->axi);
	if (ret)
		return ret;
	rounded = clk_round_rate(p->pix, want);
	if (rounded <= 0) {
		ret = rounded ? (int)rounded : -EINVAL;
		goto out;
	}
	rate = rounded;
	if (rate >= want + want / 100 || rate <= want - want / 100) {	/* V: within 1 % */
		struct clk *parent = clk_get_parent(p->pix);
		long pr;
		unsigned long r = want;

		if (!parent) {
			ret = -ENODEV;
			goto out;
		}
		pr = clk_round_rate(parent, want);
		if (pr <= 0) {
			ret = pr ? (int)pr : -EINVAL;
			goto out;
		}
		while (r < (unsigned long)pr && r <= ULONG_MAX / 2)
			r *= 2;
		ret = clk_set_rate(parent, r);
		if (!ret) {
			rounded = clk_round_rate(p->pix, want);
			if (rounded <= 0)
				ret = rounded ? (int)rounded : -EINVAL;
			else
				rate = rounded;
		}
	}
	if (!ret)
		ret = clk_set_rate(p->pix, rate);
out:
	clk_disable_unprepare(p->axi);
	if (ret)
		dev_err(p->dev, "pixel clock %lu Hz: %d\n", want, ret);
	return ret;
}

int epdc_power_clocks(struct epdc_power *p, bool on)
{
	int ret;

	if (!on) {
		clk_disable_unprepare(p->pix);
		clk_disable_unprepare(p->axi);
		return 0;
	}
	ret = clk_prepare_enable(p->axi);
	if (ret)
		goto fail;
	ret = clk_prepare_enable(p->pix);
	if (ret) {
		clk_disable_unprepare(p->axi);
		goto fail;
	}
	return 0;

fail:
	dev_err(p->dev, "clocks on: %d\n", ret);
	return ret;
}

/* how long a reading stands: the panel does not warm faster, and a reading costs a transfer */
#define TEMP_AGE	HZ

/*
 * The sensor is the e-ink PMIC's and reads while the panel is on. A failure leaves the last
 * reading and is told with it (epdc_power_temperature()). Under p->lock.
 */
static void read_temperature(struct epdc_power *p)
{
	struct thermal_zone_device *tz;
	int t;

	p->temp_at = jiffies;
	if (!p->tz_name) {
		p->temp_err = -ENODEV;
		dev_warn_once(p->dev, "no temperature sensor: the panel runs as at %d deg C\n",
			      p->celsius);
		return;
	}
	/* looked up at each reading: the zone is its driver's, which may go away */
	tz = thermal_zone_get_zone_by_name(p->tz_name);
	p->temp_err = IS_ERR(tz) ? PTR_ERR(tz) : thermal_zone_get_temp(tz, &t);
	if (p->temp_err) {
		dev_err_ratelimited(p->dev, "reading the panel temperature: %d\n", p->temp_err);
		return;
	}
	p->celsius = t / 1000;
}

/* under p->lock */
static int power_on(struct epdc_power *p, u32 range)
{
	ktime_t t0 = ktime_get();
	int ret, off;

	if (p->on)
		return 0;
	ret = regulator_enable(p->v3p3);
	if (ret) {
		dev_err(p->dev, "V3P3 on: %d\n", ret);
		return ret;
	}
	if (p->xon) {
		cancel_delayed_work_sync(&p->xon_off);
		gpiod_set_value_cansleep(p->xon, 1);
	}
	/*
	 * spec section 4, step 3: the vendor's msleep(1), which at HZ=100 (its kernel and ours)
	 * sleeps one to two jiffies; written out, so that the pause after XON stays the same
	 */
	usleep_range(10000, 20000);
	ret = epdc_power_clocks(p, true);
	if (ret)
		goto out_xon;
	epdc_hw_gate(p->hw, false);

	/* VCOM as the waveform's voltage control data say for mode 0 in this range (V: v5) */
	off = epdc_wave_vcom_offset(p->vcd, p->vcd_len, p->nt, 0, range);
	if (p->vcom_nominal > 0) {
		int uv = p->vcom_nominal - off * 3125;

		if (uv != regulator_get_voltage(p->vcom)) {
			/* a panel driven with a VCOM that is not its own keeps what it shows */
			ret = uv >= 500000 && uv <= 3050000 ?
				      regulator_set_voltage(p->vcom, uv, uv) : -ERANGE;
			if (ret) {
				dev_err(p->dev, "VCOM %d uV (offset %d): %d\n", uv, off, ret);
				goto out_clk;
			}
		}
	}

	ret = regulator_enable(p->display);
	if (ret) {
		dev_err(p->dev, "DISPLAY on: %d\n", ret);
		goto out_clk;
	}
	ret = regulator_enable(p->vcom);
	if (ret) {
		dev_err(p->dev, "VCOM on: %d\n", ret);
		regulator_disable(p->display);
		goto out_clk;
	}
	WRITE_ONCE(p->on, true);
	read_temperature(p);
	p->on_us = ktime_us_delta(ktime_get(), t0);
	p->ons++;
	return 0;

out_clk:
	epdc_hw_gate(p->hw, true);
	epdc_power_clocks(p, false);
out_xon:
	if (p->xon)
		mod_delayed_work(system_dfl_wq, &p->xon_off, usecs_to_jiffies(XON_OFF_DELAY_US));
	regulator_disable(p->v3p3);
	return ret;
}

int epdc_power_on(struct epdc_power *p, u32 range)
{
	int ret;

	mutex_lock(&p->lock);
	ret = power_on(p, range);
	mutex_unlock(&p->lock);
	return ret;
}

void epdc_power_wake(struct epdc_power *p, u32 range)
{
	if (epdc_power_is_on(p))
		return;
	WRITE_ONCE(p->wake_range, range);
	queue_work(system_highpri_wq, &p->wake);
}

/* under p->lock */
static void power_off(struct epdc_power *p)
{
	if (!p->on)
		return;
	regulator_disable(p->vcom);
	if (p->xon)
		mod_delayed_work(system_dfl_wq, &p->xon_off, usecs_to_jiffies(XON_OFF_DELAY_US));
	regulator_disable(p->display);
	epdc_hw_gate(p->hw, true);
	epdc_power_clocks(p, false);
	regulator_disable(p->v3p3);
	WRITE_ONCE(p->on, false);
}

void epdc_power_off(struct epdc_power *p)
{
	cancel_work_sync(&p->wake);		/* not on again behind this */
	mutex_lock(&p->lock);
	power_off(p);
	mutex_unlock(&p->lock);
}

int epdc_power_temperature(struct epdc_power *p, int *celsius)
{
	int ret;

	mutex_lock(&p->lock);
	if (p->on && time_after(jiffies, p->temp_at + TEMP_AGE))
		read_temperature(p);
	*celsius = p->celsius;
	ret = p->temp_err;
	mutex_unlock(&p->lock);
	return ret;
}
