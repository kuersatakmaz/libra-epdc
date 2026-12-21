# libra-epdc

[![tests](https://github.com/kuersatakmaz/libra-epdc/actions/workflows/tests.yml/badge.svg)](https://github.com/kuersatakmaz/libra-epdc/actions/workflows/tests.yml)

A Linux DRM/KMS driver for the e-paper display controller (EPDC) of the NXP i.MX6SLL, written for
the Kobo Libra 2 and its 7" E Ink panel (ED070KH3, 1680 × 1264, 300 ppi).

Programs talk to it like any other display: dumb buffers, planes, atomic commits. They declare
**what** an area shows. **How** the panel is driven – which waveform, when to clean, what may run
concurrently – is decided by the driver alone, from documented, tested rules.

```
an atomic commit  ──►  one image  ──►  one calm motion on the panel
```

| | |
|---|---|
| **Status** | In daily use on a Kobo Libra 2 since October 2026. Out of tree; built against Linux 7.2.9. |
| **Hardware** | NXP i.MX6SLL EPDC (v2) · E Ink ED070KH3 · e-ink PMIC JD9930 / FP9931 (a regulator driver of its own) |
| **Interface** | Standard KMS plus one plane property, `EPD_CONTENT` – [docs/interface.md](docs/interface.md) |
| **Size** | about 3 600 lines of C in the driver, 163 KUnit tests, a contract test program for user space |
| **License** | GPL-2.0 (binding: GPL-2.0-only OR BSD-2-Clause) |

## Why another EPDC driver

The vendor driver (NXP's `mxc_epdc_v2_fb`, 8 300 lines of fbdev plus 7 000 lines of PxP) leaves the
hard decisions to every program: each caller picks a waveform mode and an update region per
`ioctl`, and the driver merges, collides and queues them as they come. The result depends on
timing: flashes nobody asked for, two updates on the same pixels, text that arrives in pieces.

This driver turns that around.

- **An image is one motion.** Everything that changes starts together and ends together. An image
  needs at most two panel updates – one for the areas that are cleaned, one for everything else –
  and both are handed to the controller back to back, or the whole image waits.
- **No pixel is driven twice.** A pixel belongs to at most one running update. An image that needs
  a busy pixel waits as a whole; nothing is merged behind the program's back.
- **Never black by accident.** A full-panel flash happens only where the rules call for it (a
  photo appearing, an image that is to stand for long), never as a side effect.
- **A commit never waits for the panel.** It completes as soon as the driver has copied the
  pixels – a few milliseconds – and the panel catches up on its own, skipping intermediate frames
  if commits arrive faster than it can draw.
- **Ghosts are treated at their cause.** A pixel that stayed black for a long time returns
  slightly darker than pure white. The driver tracks how long each pixel stayed black and gives
  only those pixels a measured extra pulse ([dwell compensation](docs/architecture.md#dwell-compensation)).
- **Electrically it is the vendor's driver.** Clocks, panel timing, data bus, power sequence, VCOM,
  XON and temperature handling are register for register what the vendor does. That is the safety
  boundary against panel damage, and it is documented line by line:
  [docs/hardware.md](docs/hardware.md).

## How it fits together

```mermaid
flowchart TB
    app["program<br/>dumb buffers · planes · atomic commit · EPD_CONTENT"]
    subgraph driver["libra-epdc"]
        direction TB
        kms["<b>epdc_kms</b><br/>KMS objects, damage,<br/>planes composed to one gray image"]
        run["<b>epdc_run</b><br/>lock, worker thread, interrupt"]
        engine["<b>epdc_engine</b><br/>images → updates"]
        policy["epdc_policy<br/>which update, which waveform"]
        sched["epdc_sched<br/>queue, 63 LUTs"]
        wb["epdc_wb<br/>working buffer, per pixel"]
        dwell["epdc_dwell<br/>ghost compensation"]
        hw["<b>epdc_hw</b><br/>registers"]
        power["<b>epdc_power</b><br/>supplies, clocks, VCOM, temperature"]
        wave["epdc_wave<br/>waveform file"]
    end
    panel["EPDC → E Ink panel"]
    app --> kms --> run --> engine
    engine --> policy & sched & wb
    wb --> dwell
    run --> hw & power
    wave --> hw
    hw & power --> panel
```

The units in the middle row and below it (`engine`, `policy`, `sched`, `wb`, `dwell`, `wave`, and
the composition in `kms`) are pure: no hardware, no sleeping, no internal wall-clock reads. They
are tested one by one with KUnit. Only `epdc_hw` and `epdc_power` touch the machine, and they
follow [docs/hardware.md](docs/hardware.md). The full picture, including threads and locks, is in
[docs/architecture.md](docs/architecture.md).

## Using it from a program

Everything is standard KMS; `modetest`, a Wayland compositor or a few `ioctl`s all work. The one
addition is a per-plane enum property:

| `EPD_CONTENT` | meaning |
|---|---|
| `graphics` (default) | text, lines, controls |
| `photo` | a grayscale image meant to stay on screen cleanly – cleaned when it appears |
| `motion` | interactive motion (such as touch or scrolling); the driver may trade quality for speed |

```c
#include "libra_epdc.h"   /* drm/uapi: the property's name and values */

/* a page of text on the primary plane, a book cover on an overlay */
drmModeAtomicAddProperty(req, cover_plane, epd_content_id, LIBRA_EPDC_CONTENT_PHOTO);
drmModeAtomicAddProperty(req, cover_plane, fb_id, cover_fb);
drmModeAtomicCommit(fd, req, DRM_MODE_ATOMIC_NONBLOCK | DRM_MODE_PAGE_FLIP_EVENT, NULL);
/* the flip event arrives within milliseconds; the panel follows on its own */
```

Formats are `R8` (brightness, what an e-paper UI wants) and `XRGB8888` (what every program knows;
converted with the kernel's BT.601 helper). Each plane has `rotation`, so a UI can draw upright on
a panel that is mounted sideways. Damage clips (`FB_DAMAGE_CLIPS`) keep updates small. All 35 rules and their rationale:
[docs/interface.md](docs/interface.md).

## Building

The driver is built as part of a kernel, not on its own.

```sh
LINUX=~/src/linux-7.2.9
cp -r drm                       $LINUX/drivers/gpu/drm/libra-epdc
cp bindings/display/imx/*.yaml  $LINUX/Documentation/devicetree/bindings/display/imx/
patch -d $LINUX -p1 < integration/0001-drm-hook-libra-epdc.patch
# then: CONFIG_DRM=y, CONFIG_DRM_LIBRA_EPDC=y
```

[`integration/imx6sll-kobo-libra2-epdc.dtsi`](integration/imx6sll-kobo-libra2-epdc.dtsi) is the
device tree node of the Libra 2. The board needs a regulator driver for its e-ink PMIC
(`fp9931` in mainline covers the JD9930) and a thermal zone on the PMIC's sensor.

### The waveform

An E Ink panel is driven by a waveform file that is calibrated for its batch and ships on the
device. **It is not in this repository and never will be**; neither are VCOM values or anything
else read from a device. The driver gets the waveform from one of two places:

1. the copy the vendor boot loader leaves in memory, announced on the kernel command line
   (`waveform_p=`, `waveform_sz=`) – what a Kobo does on its own, or
2. a firmware file, `imx/epdc/epdc_20210422_ED070KH3.fw` (or fallback `imx/epdc/epdc.fw`), that
   you extract from your own device.

The file is checked before it is used (format version, every offset and table inside it, the
modes the driver needs). Without a valid waveform the DRM device never appears and the panel is
never driven; the kernel log says why.

For tests without any device data, `test/wave/synthetic.py` generates a synthetic file in the
same format. It exists for emulators only. Never give it to a real panel.

## Testing

```sh
test/kunit.sh $LINUX            # 163 unit tests, in QEMU on 32-bit ARM
test/submission.sh $LINUX       # the driver as a two-patch series through checkpatch --strict
test/wave/test.sh               # the waveform parser against the synthetic file
```

`test/contract/` is a user-space program that checks every externally visible rule of the
interface against `/dev/dri/card0`, on an emulator or on the device. What each layer of testing
covers, and what has been verified on real hardware and what has not:
[docs/testing.md](docs/testing.md).

## Repository map

| path | what |
|---|---|
| [`drm/`](drm) | the driver (`CONFIG_DRM_LIBRA_EPDC`), one small unit per file |
| [`drm/tests/`](drm/tests) | KUnit tests, one suite per unit |
| [`drm/uapi/libra_epdc.h`](drm/uapi/libra_epdc.h) | what the driver adds to standard KMS |
| [`bindings/`](bindings) | the device tree binding |
| [`integration/`](integration) | the kernel hook patch and the Libra 2's device tree node |
| [`test/`](test) | test runners, the contract tests, the synthetic waveform |
| [`docs/interface.md`](docs/interface.md) | the interface, rule by rule (S1–S35) |
| [`docs/architecture.md`](docs/architecture.md) | units, threads, the life of an image, dwell compensation |
| [`docs/hardware.md`](docs/hardware.md) | every register and power step, against the vendor driver |
| [`docs/testing.md`](docs/testing.md) | what is tested where, test-writing rules, and what is not |
| [`AGENTS.md`](AGENTS.md) | concise contributor & AI-agent rules (also linked from [`CLAUDE.md`](CLAUDE.md)) |

## Limits

Stated plainly, because an e-paper driver that overpromises damages trust or panels:

- One SoC, one panel. Other panels need their timing added (`epdc_hw.c`) and, for ghost
  compensation, their own measurements (`epdc_dwell.c`); without measurements a panel simply gets
  no compensation.
- Built in only (the boot loader's waveform arrives on the command line).
- Dwell compensation is measured between 24 and 30 °C. Outside that range the nearest measured
  curve is used.
- The interface has one property that standard KMS does not have. It is small, documented, and
  justified in ([S13](docs/interface.md#3-planes)), but it is not an upstream KMS property.
- Not submitted upstream. Known gaps toward that are listed in
  [docs/architecture.md](docs/architecture.md#toward-upstream).

## Contributing

See [CONTRIBUTING.md](CONTRIBUTING.md). The short version: the interface is specified before it is
implemented, tests come first, hardware knowledge stays in the driver, and nothing electrical
changes without a line in [docs/hardware.md](docs/hardware.md).

## License

GPL-2.0, like the kernel it is built into; see [LICENSE](LICENSE) and [`LICENSES/`](LICENSES).
The register definitions in `drm/epdc_regs.h` are Freescale's (GPL-2.0-or-later, notice kept).
The device tree binding is dual-licensed GPL-2.0-only OR BSD-2-Clause, as bindings are.
