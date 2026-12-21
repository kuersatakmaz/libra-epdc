// SPDX-License-Identifier: GPL-2.0
/*
 * Copyright (C) 2026 Kuersat Akmaz
 *
 * libra-epdc: the e-ink display controller (EPDC) of the NXP i.MX6SLL in the Kobo Libra 2 as a
 * DRM/KMS device (docs/interface.md).
 *
 * The platform driver: the device tree's facts, the resources, the waveform, the EPDC set up and
 * the panel initialized (INIT) - and only then the DRM device (S2); a probe that fails says why.
 * Suspend and shutdown leave the last image standing (S23, S24). The units: epdc_kms (DRM side),
 * epdc_run (lock, worker, interrupt), epdc_engine (images to updates), epdc_hw (registers),
 * epdc_power (supplies).
 */
#include <drm/clients/drm_client_setup.h>
#include <drm/drm_atomic_helper.h>
#include <drm/drm_drv.h>
#include <drm/drm_fbdev_shmem.h>
#include <drm/drm_gem_shmem_helper.h>
#include <drm/drm_ioctl.h>
#include <drm/drm_managed.h>
#include <drm/drm_panel.h>
#include <linux/dma-mapping.h>
#include <linux/firmware.h>
#include <linux/interrupt.h>
#include <linux/io.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/pinctrl/consumer.h>
#include <linux/platform_device.h>
#include <linux/sizes.h>
#include <linux/slab.h>

#include "epdc_debugfs.h"
#include "epdc_hw.h"
#include "epdc_kms.h"
#include "epdc_power.h"
#include "epdc_run.h"
#include "epdc_wave.h"
#include "epdc_wb.h"
#include "uapi/libra_epdc.h"

#define STAY_MS 5000 /* S24: the longest wait for the last image before the panel goes off */

struct epdc_dev {
	struct drm_device drm;
	struct device *dev;
	struct epdc_kms kms;
	struct epdc_kms_panel facts;
	struct epdc_run run;
	struct epdc_hw hw;
	struct epdc_power power;
	struct epdc_wave_info wi;
	u8 *wave;			/* the waveform data the EPDC reads */
	u16 *wb, *shadow;
	int irq;
};

/* waveform_p= / waveform_sz=: the copy the vendor U-Boot loads to the end of RAM */
static phys_addr_t bootloader_waveform_p;
static unsigned long bootloader_waveform_sz;

static int __init epdc_waveform_p(char *s)
{
	bootloader_waveform_p = memparse(s, NULL);
	return 1;
}
__setup("waveform_p=", epdc_waveform_p);

static int __init epdc_waveform_sz(char *s)
{
	bootloader_waveform_sz = memparse(s, NULL);
	return 1;
}
__setup("waveform_sz=", epdc_waveform_sz);

DEFINE_DRM_GEM_FOPS(epdc_fops);

static const struct drm_driver epdc_driver = {
	.driver_features = DRIVER_GEM | DRIVER_MODESET | DRIVER_ATOMIC,		/* S1 */
	.fops = &epdc_fops,
	DRM_GEM_SHMEM_DRIVER_OPS,
	DRM_FBDEV_SHMEM_DRIVER_OPS,
	.name = LIBRA_EPDC_DRIVER_NAME,
	.desc = "E-ink display controller of the i.MX6SLL (Kobo Libra 2)",
	.major = 1,
	.minor = 0,
};

/* the waveform file checked, its data copied where the EPDC reads them */
static int take_waveform(struct epdc_dev *d, const u8 *f, size_t size)
{
	dma_addr_t phys;
	char name[256];
	int ret, n;

	ret = epdc_wave_parse(f, size, &d->wi);
	if (ret) {
		dev_err(d->dev,
			"waveform not usable (%d, mode version 0x%02x): the panel stays off\n", ret,
			size > EPDC_WAVE_OFF_VERSION ? f[EPDC_WAVE_OFF_VERSION] : 0);
		return ret;
	}
	n = epdc_wave_name(f + d->wi.data, size - d->wi.data, &d->wi, name, sizeof(name) - 1);
	dev_info(d->dev,
		 "waveform 0x%02x, %u modes, %u temperature ranges, Extra Waveform Data: %s\n",
		 d->wi.version, d->wi.nm, d->wi.nt, n >= 0 ? name : "(none)");
	d->wave = dmam_alloc_coherent(d->dev, d->wi.size, &phys, GFP_KERNEL);
	if (!d->wave)
		return -ENOMEM;
	memcpy(d->wave, f + d->wi.data, d->wi.size);
	d->hw.wave = phys;
	d->hw.pts = d->wi.luts & 0xc;		/* V: WAVEFORM_HDR_LUT_ADVANCED_ALGO_MASK */
	if (d->wi.vcd) {
		d->power.vcd_len = d->wi.vcd_end - d->wi.vcd;
		d->power.vcd = devm_kmemdup(d->dev, f + d->wi.data + d->wi.vcd, d->power.vcd_len,
					    GFP_KERNEL);
		if (!d->power.vcd)
			return -ENOMEM;
	}
	d->power.nt = d->wi.nt;
	return 0;
}

/* the waveform: the boot loader's copy, else the panel's firmware file, else the general one */
static int load_waveform(struct epdc_dev *d)
{
	const struct firmware *fw;
	char name[64];
	int ret;

	if (bootloader_waveform_p && bootloader_waveform_sz >= 0x40 &&
	    bootloader_waveform_sz <= SZ_16M &&
	    region_intersects(bootloader_waveform_p, bootloader_waveform_sz, IORESOURCE_SYSTEM_RAM,
			      IORES_DESC_NONE) == REGION_DISJOINT) {
		const u8 *data =
			memremap(bootloader_waveform_p, bootloader_waveform_sz, MEMREMAP_WB);

		if (data) {
			ret = take_waveform(d, data, bootloader_waveform_sz);
			memunmap((void *)data);
			if (!ret) {
				dev_info(d->dev, "waveform from the boot loader\n");
				return 0;
			}
		}
	}
	snprintf(name, sizeof(name), "imx/epdc/epdc_%s.fw", d->hw.panel->name);
	ret = request_firmware(&fw, name, d->dev);
	if (ret)
		ret = request_firmware(&fw, "imx/epdc/epdc.fw", d->dev);
	if (ret) {
		dev_err(d->dev, "no waveform (%s): the panel stays off\n", name);
		return ret;
	}
	ret = take_waveform(d, fw->data, fw->size);
	release_firmware(fw);
	return ret;
}

/* spec section 3: the first update after the waveform, INIT over the whole panel on LUT 0 */
static int init_panel(struct epdc_dev *d)
{
	const struct epdc_hw_panel *p = d->hw.panel;
	u32 range = epdc_wave_range(&d->wi, EPDC_POWER_DEFAULT_TEMP);
	u32 frames = epdc_wave_frames(d->wave, &d->wi, EPDC_WAVE_INIT, range);
	unsigned long limit =
		frames * 11765UL * 2 + 1000000; /* twice its frames at 85 Hz, and 1 s */
	bool underrun;
	int ret;

	ret = epdc_power_on(&d->power, range);
	if (ret)
		return ret;	/* a panel that was not initialized is not drawn on */
	epdc_hw_submit_fixed(&d->hw, 0, EPDC_WAVE_INIT,
			     (struct epdc_rect){ 0, 0, p->xres, p->yres }, 0xff, range);
	epdc_hw_handoff(&d->hw, 0, NULL);
	if (epdc_hw_wait_lut(&d->hw, 0, limit))
		dev_err(d->dev, "INIT update (%u frames) not done after %lu ms\n", frames,
			limit / 1000);
	epdc_hw_ack(&d->hw, &underrun);
	epdc_power_off(&d->power); /* as the vendor: go on (the next updates draw anyway) */
	return 0;
}

/*
 * The waveform, the EPDC set up, the panel initialized (INIT) - and only then the DRM device
 * (S2). Takes over a second: the driver probes asynchronously.
 */
static int bring_up(struct epdc_dev *d)
{
	const struct epdc_hw_panel *p = d->hw.panel;
	int ret;

	ret = load_waveform(d);
	if (ret)
		return ret;
	ret = epdc_power_pixclock(&d->power, p->pixclock);
	if (ret)
		return ret;
	ret = epdc_power_clocks(&d->power, true);
	if (ret)
		return ret;
	ret = epdc_hw_init_settings(&d->hw, epdc_wave_range(&d->wi, EPDC_POWER_DEFAULT_TEMP));
	epdc_power_clocks(&d->power, false);
	if (ret)
		return dev_err_probe(d->dev, ret, "the EPDC stays in its reset\n");
	ret = init_panel(d);
	if (ret)
		return ret;

	ret = epdc_run_init(&d->run, d->dev, &d->hw, &d->power, d->irq, p->xres, p->yres, d->wb,
			    d->shadow, &d->wi, p->dwell);
	if (ret)
		return ret;
	ret = epdc_kms_init(&d->kms, &d->drm, &d->facts, &epdc_run_screen, &d->run);
	if (ret)
		goto fail_run;
	epdc_debugfs_init(&d->drm, &d->run);
	epdc_run_start(&d->run);
	ret = drm_dev_register(&d->drm, 0);
	if (ret)
		goto fail_run;
	/* the kernel's own clients, where it is built with them: fbdev emulation, the console */
	drm_client_setup(&d->drm, NULL);
	dev_info(d->dev, "EPDC version 0x%08x, panel %s %ux%u, %u-bit bus: %s ready\n",
		 d->hw.version, p->name, p->xres, p->yres, d->hw.sddo_width,
		 d->drm.primary->kdev ? dev_name(d->drm.primary->kdev) : "card");
	return 0;

fail_run:
	epdc_run_fini(&d->run);
	return ret;
}

static void free_shadow(void *shadow)
{
	kvfree(shadow);
}

static int epdc_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct device_node *panel __free(device_node) = NULL;
	const char *name = NULL;
	struct epdc_dev *d;
	dma_addr_t wb_phys;
	u32 n, i, mm;
	int ret;

	d = devm_drm_dev_alloc(dev, &epdc_driver, struct epdc_dev, drm);
	if (IS_ERR(d))
		return PTR_ERR(d);
	d->dev = dev;
	platform_set_drvdata(pdev, d);

	/* the panel: its node (bindings/display/imx/fsl,imx6sll-epdc.yaml) names it */
	panel = of_get_child_by_name(dev->of_node, "panel");
	if (!panel)
		return dev_err_probe(dev, -ENODEV, "no panel node\n");
	of_property_read_string(panel, "compatible", &name);
	d->hw.panel = epdc_hw_panel(name);
	if (!d->hw.panel)
		return dev_err_probe(dev, -ENODEV,
				     "panel %s unknown: its timing is not in this driver\n",
				     name ? name : "(none)");
	d->hw.sddo_width = 8;
	of_property_read_u32(dev->of_node, "fsl,sddo-width", &d->hw.sddo_width);
	if (d->hw.sddo_width != 8 && d->hw.sddo_width != 16)
		return dev_err_probe(dev, -EINVAL, "fsl,sddo-width must be 8 or 16\n");

	/* what DRM tells the programs (S5, S6): the mode's facts and how the panel is mounted */
	d->facts = (struct epdc_kms_panel){ .w = d->hw.panel->xres, .h = d->hw.panel->yres,
					    .hz = d->hw.panel->hz,
					    .orientation = DRM_MODE_PANEL_ORIENTATION_UNKNOWN };
	if (!of_property_read_u32(panel, "width-mm", &mm))
		d->facts.width_mm = mm;
	if (!of_property_read_u32(panel, "height-mm", &mm))
		d->facts.height_mm = mm;
	ret = of_drm_get_panel_orientation(panel, &d->facts.orientation);
	if (ret)
		return dev_err_probe(dev, ret, "rotation\n");

	d->hw.regs = devm_platform_ioremap_resource(pdev, 0);
	if (IS_ERR(d->hw.regs))
		return PTR_ERR(d->hw.regs);
	d->irq = platform_get_irq(pdev, 0);
	if (d->irq < 0)
		return d->irq;
	ret = dma_set_mask_and_coherent(dev, DMA_BIT_MASK(32));
	if (ret)
		return ret;
	ret = epdc_power_init(&d->power, dev, &d->hw);
	if (ret)
		return ret;

	n = d->hw.panel->xres * d->hw.panel->yres;
	d->wb = dmam_alloc_coherent(dev, n * sizeof(u16), &wb_phys, GFP_KERNEL);
	d->shadow = kvmalloc_array(n, sizeof(u16), GFP_KERNEL);
	if (!d->wb || !d->shadow) {
		kvfree(d->shadow);
		ret = -ENOMEM;
		goto fail_power;
	}
	ret = devm_add_action_or_reset(dev, free_shadow, d->shadow);
	if (ret)
		goto fail_power;
	d->hw.wb = wb_phys;
	for (i = 0; i < n; i++) {		/* as the vendor: 0x00F0 */
		d->shadow[i] = EPDC_WB_WHITE;
		d->wb[i] = EPDC_WB_WHITE;
	}

	ret = devm_request_irq(dev, d->irq, epdc_run_irq, IRQF_NO_AUTOEN, LIBRA_EPDC_DRIVER_NAME,
			       &d->run);
	if (ret)
		goto fail_power;
	ret = bring_up(d);
	if (ret) {
		epdc_power_fini(&d->power);
		return dev_err_probe(dev, ret, "the panel is not used\n");
	}
	return 0;

fail_power:
	epdc_power_fini(&d->power);
	return ret;
}

/*
 * Unplug DRM first so no new commit arrives, finish the last image on the panel (S24) so no
 * update is cut off by its supply going away, then halt and release resources.
 */
static void epdc_remove(struct platform_device *pdev)
{
	struct epdc_dev *d = platform_get_drvdata(pdev);

	drm_dev_unplug(&d->drm);
	epdc_run_finish_and_halt(&d->run, STAY_MS);
	epdc_run_fini(&d->run);
	epdc_power_fini(&d->power);
}

/* S23, S24: the last image on the panel, then the panel off - the CRTC stays as it is */
static void epdc_shutdown(struct platform_device *pdev)
{
	struct epdc_dev *d = platform_get_drvdata(pdev);

	epdc_run_finish_and_halt(&d->run, STAY_MS);
}

static int epdc_suspend(struct device *dev)
{
	struct epdc_dev *d = dev_get_drvdata(dev);

	epdc_run_finish_and_halt(&d->run, STAY_MS);
	pinctrl_pm_select_sleep_state(dev);
	return 0;
}

/* S25: the image unchanged; the EPDC set up anew (it lost its registers in deep sleep) */
static int epdc_resume(struct device *dev)
{
	struct epdc_dev *d = dev_get_drvdata(dev);

	pinctrl_pm_select_default_state(dev);
	epdc_run_resume(&d->run);
	return 0;
}

static DEFINE_SIMPLE_DEV_PM_OPS(epdc_pm_ops, epdc_suspend, epdc_resume);

static const struct of_device_id epdc_of_match[] = {
	{ .compatible = "fsl,imx6sll-epdc" },
	{ }
};
MODULE_DEVICE_TABLE(of, epdc_of_match);

static struct platform_driver epdc_platform_driver = {
	.probe = epdc_probe,
	.remove = epdc_remove,
	.shutdown = epdc_shutdown,
	.driver = {
		.name = LIBRA_EPDC_DRIVER_NAME,
		/* the waveform and INIT take over a second: not in the way of the boot */
		.probe_type = PROBE_PREFER_ASYNCHRONOUS,
		/* the panel's driver is not unbound while it runs */
		.suppress_bind_attrs = true,
		.of_match_table = epdc_of_match,
		.pm = pm_sleep_ptr(&epdc_pm_ops),
	},
};
module_platform_driver(epdc_platform_driver);

MODULE_AUTHOR("Kuersat Akmaz");
MODULE_DESCRIPTION("E-ink display controller of the i.MX6SLL (Kobo Libra 2), DRM");
MODULE_LICENSE("GPL");
