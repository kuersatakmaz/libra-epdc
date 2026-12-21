# What the driver does electrically

This file is the driver's **safety boundary**. An e-paper panel can be damaged by the wrong
voltages, the wrong order of supplies or the wrong timing, and nothing in software can see that
damage happen. So everything that concerns clocks, panel timing, the data bus, the power sequence,
VCOM, XON and temperature is done **exactly as the vendor's driver does it** – the driver the
panel has been running with in millions of devices.

Each line below gives a value, where the vendor driver sets it, and where this driver does.
**Whoever changes something electrical changes this file first, and says why.** Code comments
refer to the sections here ("spec section 4", "V:" for the vendor's name of a thing).

What the driver decides freely is everything above this line: which pixels belong to which
update, in which order updates start, which waveform mode an area gets. Those choices only select
among the waveforms the panel's own file provides.

## 0. Sources

| | what | version |
|---|---|---|
| **V** | The vendor driver, `drivers/video/fbdev/mxc/mxc_epdc_v2_fb.c` (NXP, with Netronix's changes for Kobo), in Andreas Kemnade's port to current kernels (`github.com/akemnade/linux`, branch `kobo/epdc-v6.8`; GPL-2.0-or-later), built against Linux 7.2.9 with the Libra 2's 16-bit data bus and FIFO settings | line numbers below refer to that file (8 294 lines) |
| **L** | This driver | functions named below |
| **R** | A register dump of the vendor driver in a full-system emulator of the Libra 2, taken after an update and the panel's power-down | the reference of `drm/tests/epdc_hw_test.c` |

**R** is the vendor driver running with *this project's* device tree. What it would do only with
Kobo's own device tree is in section 8.

## 1. Panel and clocks

Panel ED070KH3 (Kobo Libra 2): `ed070kh3_mode` (V 636–652) and the entry "14 Kobo Libra 2" in
`panel_modes[]` (V 878–890); here `panels[]` in `epdc_hw.c`.

| | value | V |
|---|---|---|
| native resolution | 1680 × 1264 | `ed070kh3_mode` |
| frame rate of the mode | 85 Hz | `.refresh = 85` (informative only) |
| pixel clock | 120 000 000 Hz | `.pixclock = 120000000` |
| left / right margin | 24 / 200 | `ed070kh3_mode` |
| upper / lower margin | 4 / 14 | 〃 |
| hsync_len / vsync_len | 36 / 1 | 〃 |
| vscan_holdoff | 4 | `panel_modes[14]` |
| sdoed_width / sdoed_delay | 10 / 20 | 〃 |
| sdoez_width / sdoez_delay | 10 / 20 | 〃 |
| GDCLK_HP / GDSP_OFF / GDOE_OFF / gdclk_offs | 912 / 611 / 0 / 59 | 〃 |
| num_ce | 1 | 〃 |
| data bus | 16 bit, 8 pixels per SDCLK | device tree, `fsl,sddo-width = <16>` |

**Setting the pixel clock** (V 6125–6149; L `epdc_power_pixclock()`, the same):
`clk_round_rate(pix, 120 MHz)`; if the result is off by 1 % or more, the parent clock is set to
the smallest multiple of 120 MHz that is at least its rounded rate, and the rate is rounded again;
then `clk_set_rate(pix, …)`. The device tree fixes the parent to PLL3_PFD2 at 480 MHz
(`assigned-clocks`). L checks every result and does not use the panel if one fails; V does not
check.

## 2. Basic setup: `epdc_init_settings()`

V 1913–2138; L `epdc_hw_init_settings()`. Both run in this order; V in its "standard mode"
(`#define EPDC_STANDARD_MODE`, V 74: an external 16-bit working buffer, no PxP update buffer).

1. Clocks AXI and PIX on.
2. Reset: `CTRL_SET = SFTRST`; wait for `CTRL.CLKGATE`; `CTRL_CLEAR = SFTRST`;
   `CTRL_CLEAR = CLKGATE`; wait until neither SFTRST nor CLKGATE is set. (V waits without a limit.
   L waits 10 ms each, writes the registers all the same, and reports the failure: the panel is
   then not used.)
3. The registers below.
4. `WVADDR`, `WB_ADDR`, `WB_ADDR_TCE` to the waveform and the working buffer.
5. Clocks off.

| register | value in R | meaning | V |
|---|---|---|---|
| `CTRL` (0x000) | `0x40000040` | UPD_DATA_SWIZZLE = ALL_BYTES_SWAP (0x40), LUT_DATA_SWIZZLE = NO_SWAP; CLKGATE set because the panel was off when R was taken | 1942–1947 |
| `FORMAT` (0x050) | `0x00002400` | TFT 2 bit, WB_TYPE = EXTERNAL16 (0x2000), BUF_PIXEL = P4N (0x400), default TFT pixel 0 | 1953 |
| `WB_FIELD3` (0x090) | `0x0000e881` | USAGE = PTS (7), FROM 8, TO 8, LEN 1: bits 9:8 of the working buffer are the transition state. Only if the waveform is "advanced" (header bits 0xC) | 1964–1975 |
| `WB_FIELD0..2` | `0` | unused | reset value |
| `FIFOCTRL` (0x0A0) | `0x8000fffe` | ENABLE_PRIORITY, INIT_LEVEL 0, H_LEVEL 255, L_LEVEL 254: the 16-bit bus at 120 MHz must not run dry | 1982 |
| `TEMP` (0x1A0) | the range | first the range of 20 °C (`DEFAULT_TEMP`), later the measured one | 1992 |
| `RES` (0x040) | `0x04f00690` | 1264 << 16 \| 1680 | 1995 |
| `TCE_CTRL` (0x200) | `0x00040007` | VSCAN_HOLDOFF 4, SDDO_WIDTH_16BIT (0x4), PIXELS_PER_SDCLK_8 (3); VCOM manual, no DDR/LVDS/dual scan | 2026 |
| `TCE_HSCAN1` (0x260) | `0x00240024` | LINE_SYNC_WIDTH 36, LINE_SYNC 36 (both `hsync_len`) | 1882–1891 |
| `TCE_HSCAN2` (0x280) | `0x00c80018` | LINE_END 200, LINE_BEGIN 24 | 1893–1898 |
| `TCE_VSCAN` (0x2A0) | `0x000e0401` | FRAME_END 14, FRAME_BEGIN 4, FRAME_SYNC 1 | 1900–1911 |
| `TCE_OE` (0x2C0) | `0x0a140a14` | SDOED 10/20, SDOEZ 10/20 | 2049 |
| `TCE_TIMING1` (0x300) | `0` | no shift | 2052 |
| `TCE_TIMING2` (0x310) | `0x03900263` | GDCLK_HP 912, GDSP_OFFSET 611 | 2060 |
| `TCE_TIMING3` (0x320) | `0x0000003b` | GDOE_OFFSET 0, GDCLK_OFFSET 59 | 2068 |
| `TCE_SDCFG` (0x220) | `0x00314690` | SDCLK_HOLD, SDSHR, NUM_CE 1, SDDO_REFORMAT = FLIP_PIXELS, PIXELS_PER_CE 1680 | 2088 |
| `TCE_GDCFG` (0x240) | `0x00000010` | GDRL (V writes the constant `EPDC_TCE_SDCFG_GDRL`; its value is that of GDCFG.GDRL) | 2097 |
| `TCE_POLARITY` (0x2E0) | `0x0000000e` | SDLE, SDOE, GDOE active high; SDCE and GDSP active low | 2110 |
| `IRQ_MASK` (0x400) | `0x00040000` | only TCE_UNDERRUN | 2113 |
| `GPIO` (0x700) | `0` | PWRCTRL 0, BDR 0 | 2123 |
| `PIGEON_CTRL0/1` | `0` | unused | – |
| `UPD_ADDR` / `UPD_STRIDE` | `0` / `0` | standard mode: no update buffer | 1590–1597, 5605–5609 |
| `WVADDR` / `WB_ADDR` / `WB_ADDR_TCE` | set; `WB_ADDR == WB_ADDR_TCE` | addresses (where they point may differ) | 2125–2127 |

Not written in standard mode: `AUTOWV_LUT` (V 1993–1998 only without standard mode;
`epdc_set_update_waveform()` returns at once in standard mode, V 1563–1564). L does not write it
either.

## 3. The first update after the waveform is loaded: INIT

V 2312–2323 (`epdc_init_sequence`) and 5582–5627 (`draw_mode0`, the update from 5605);
L `init_panel()` in `epdc_drv.c`.

1. `epdc_init_settings()`.
2. Power on (section 4).
3. Interrupts for the working buffer and LUT 0 on.
4. An update over the whole native panel: `UPD_CORD = 0`, `UPD_SIZE = 1680 × 1264`,
   `UPD_STRIDE = 0`, `UPD_FIXED` = FIXNP 0xFF and FIXCP 0xFF with both enable bits, `UPD_CTRL` =
   USE_FIXED | mode `mode_init` (0) | LUT 0 | FULL | bit 31.
5. Wait until LUT 0 is no longer active. V: at most 40 × 100 ms, then logs an error and
   continues. L: at most twice the frame count of the INIT waveform at 85 Hz plus 1 s (computed
   from the file), then likewise logs an error and continues. Electrically the same: in both cases
   the update itself runs to completion; only the timeout differs.
6. Power off (section 4), at once.

If the supply does not come on for INIT, L does not register the display at all (a panel that was
never initialized is not drawn on).

## 4. Power: on and off

### On (V `epdc_powerup()` 2148–2267; L `power_on()` in `epdc_power.c`)

| step | V | L |
|---|---|---|
| 1. regulator V3P3 on | ✓ | ✓ |
| 2. cancel the XON-off timer, XON high | ✓ | ✓ |
| 3. wait | `msleep(1)` | `usleep_range(10000, 20000)` (*) |
| 4. take runtime PM (bus frequency high) | `pm_runtime_get_sync` | **missing**, see 8.2 |
| 5. clocks AXI, PIX on; `CTRL_CLEAR = CLKGATE` | ✓ | ✓ |
| 6. VCOM from the waveform's voltage control data (mode 0, the current temperature range): `vcom = vcom_nominal − offset × 3125 µV`, only if different from the present value and within 0.5 to 3.05 V | ✓, outside the range: logs an error and continues | ✓, outside the range or if the regulator refuses: the panel does not come on |
| 7. regulator DISPLAY on | ✓ | ✓ |
| 8. regulator VCOM on | ✓ | ✓ |
| 9. read the temperature from the thermal zone, set the range | ✓ | ✓ |

(*) At `HZ=100` (the vendor's kernel and this project's), `msleep(1)` sleeps one to two jiffies:
10 to 20 ms. The driver writes out exactly that window, as `checkpatch.pl` and
`Documentation/timers/delay_sleep_functions.rst` ask. The pause after XON stays the same.

The pauses between the voltages (VPOS/VNEG/VCOM) are enforced by the regulator driver of the
e-ink PMIC (fp9931 / JD9930), not by the EPDC driver.

**The temperature and the range (steps 6 and 9).** The sensor sits in the e-ink PMIC and reads only
while the panel is powered, so VCOM is set (step 6) from the range of the reading before. V and L
are alike in that. The *waveform* range of the update that follows is another matter: L reads the
temperature again once the supply is on and starts the image with that range
([interface.md](interface.md), S33).

### Off (V `epdc_powerdown()` 2269–2310; L `power_off()`)

| step | V | L |
|---|---|---|
| 1. regulator VCOM off | ✓ | ✓ |
| 2. XON timer: XON low 2 750 000 µs later (`xon_off_day_delay_us`) | ✓ | ✓ |
| 3. regulator DISPLAY off | ✓ | ✓ |
| 4. `CTRL_SET = CLKGATE`, clocks PIX, AXI off | ✓ | ✓ |
| 5. release runtime PM | `pm_runtime_put_sync_suspend` | **missing**, see 8.2 |
| 6. regulator V3P3 off | ✓ | ✓ |

**When:** V powers down after the last update once `pwrdown_delay` has passed; the default is 0
(at once). L likewise: the engine reports idle, and the supply goes off.

**Never in the middle of an update.** Before suspend, shutdown, or driver removal, L waits for
the running updates to end (at most 5 s) before powering the supply down. When the driver is
removed it also waits out the XON delay instead of pulling XON low at once.

## 5. Sending an update

V `epdc_submit_update()` 1599–1647 in standard mode, preceded by
`epdc_set_update_coord/dimensions/stride`; L `epdc_hw_submit()`.

1. `TEMP` = the range of the current temperature.
2. `UPD_ADDR = 0`, `UPD_CORD = y << 16 | x`, `UPD_SIZE = h << 16 | w` (native panel coordinates),
   `UPD_STRIDE = 0`.
3. `UPD_FIXED = 0` (except INIT).
4. `UPD_CTRL` = bit 31 | LUT << 16 | mode << 8 | FULL (bit 0) for a full update. In standard mode V
   always sets bit 31 (V 1638–1640). `epdc_regs.h` calls bit 31 `USE_FIXED`; with `UPD_FIXED = 0`
   the fixed values are not enabled. What else bit 31 does in standard mode is not documented; it
   is set as V sets it.
5. In R: `UPD_CTRL = 0x80030201` (bit 31, LUT 3, mode 2 = GC16, FULL).

A difference in procedure, not an electrical one: V remembers the last mode and replaces A2 by DU
if no DU ran before (V 1605–1609). L drives neither A2 nor DU.

**Which pixels an update drives** is where this driver differs most from how the vendor driver is
*used*, and not at all from what it does electrically. The EPDC drives, in the rectangle it is
given, every pixel whose working-buffer word carries the update's LUT number. V lets the PxP write
those words; L writes them itself (`epdc_wb.c`). Pixels of another running LUT inside the
rectangle are left alone by the EPDC in both cases ([interface.md](interface.md), S31).

## 6. Temperature

- Default 20 °C (`DEFAULT_TEMP`, V 100; L `EPDC_POWER_DEFAULT_TEMP`); the range of that until the
  first reading.
- The range: the first `i` with `bound[i] ≤ t < bound[i+1]` in the waveform's temperature table
  (V `mxc_epdc_fb_get_temp_index` 2892–2929; L `epdc_wave_range()`). Below the lowest: 0; at or
  above the highest: the last; otherwise V takes index 0 with an error message, L the last range.
  With rising bounds – every valid file – that last case does not occur.
- Read at power-up from the thermal zone of the e-ink PMIC, and at most once a second while the
  panel stays on. A reading that fails leaves the last one in place and is counted
  ([interface.md](interface.md), S27).

## 7. Suspend, resume, shutdown

| event | V | L |
|---|---|---|
| suspend | pins to their sleep state (`EPD_SUSPEND_BLANK` is not set, V 112) | waits until no LUT runs (at most 5 s), switches the panel off, pins to their sleep state |
| resume | pins back, restore QoS (if in the device tree), `epdc_init_settings()` | pins back, `epdc_hw_init_settings()` |
| system shutdown | `mxc_epdc_fb_shutdown()` | waits at most 5 s, switches the panel off |

## 8. Open points and limits

1. **QoS and GPR.** V sets bus priorities (`qos` in the device tree, V 6358, 7129–7160) and a GPR
   bit (V 6316–6327) **only** if the device tree has the references. This project's does not, so
   R does not show them either. Whether Kobo's own system sets them, and whether they help against
   underruns of the 16-bit bus (today: the `FIFOCTRL` priority), is open. The counter to watch on
   a device: `underruns` in debugfs `epdc_counters`.
2. **Bus frequency through runtime PM.** V requests the high bus frequency at power-up
   (`request_bus_freq(BUS_FREQ_HIGH)` in its runtime PM callbacks) and releases it at power-down.
   Mainline has no `request_bus_freq`; L omits runtime PM. The same counter tells whether the bus
   keeps up.
3. **What the register comparison does not check:** the order and pauses of the power sequence
   (section 4), the INIT sequence (section 3) and the pixel clock. They are checked by reading the
   two drivers side by side, which is what this file records.
4. **Bit 31 of `UPD_CTRL`** (section 5): set as V sets it; its meaning in standard mode is not
   documented.
5. **XON across a suspend.** The 2.75 s timer that pulls XON low is an ordinary kernel timer. If
   the system suspends within those 2.75 s, XON is pulled low only after the resume.

## 9. How this is checked

- `drm/tests/epdc_hw_test.c` (KUnit): every configuration register of section 2 against R, and
  `UPD_CTRL` for an update.
- In the full-system emulator the driver's registers after a real update are compared with R.
- On the device: the driver has run the panel daily since October 2026. That confirms that it
  works; it is not a substitute for oscilloscope measurements of voltages or timing, which have
  not been taken.
