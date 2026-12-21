# The interface (DRM/KMS)

This is the contract between the driver and the programs that use it. Every rule has a number
(S1, S2, …). Tests name the rule they check; code comments name the rule they implement. **A
change to this file is a change to the interface**, and it is made here first.

The interface stays as close to standard DRM/KMS as an e-paper panel allows. Where it deviates,
the rule is marked **Deviation** and says why. References to Linux mean 7.2.9.

Contents: [1 Device](#1-device) · [2 Objects](#2-objects) · [3 Planes](#3-planes) ·
[4 Commits](#4-commits) · [5 Active and inactive](#5-active-and-inactive) ·
[6 Suspend and shutdown](#6-suspend-and-shutdown) · [7 Errors](#7-errors) ·
[8 Calm updates](#8-calm-updates-an-image-is-one-motion) ·
[9 Diagnostics](#9-diagnostics-debugfs-not-a-stable-interface) · [10 History](#10-history)

## 1. Device

- **S1** One DRM device with the driver name `libra-epdc` and the features `DRIVER_GEM |
  DRIVER_MODESET | DRIVER_ATOMIC`. No render node. Where the kernel is built with them, the driver
  serves the kernel's own clients (fbdev emulation, the console): a program that knows nothing
  about e-paper gets its picture without any setting. If you enable fbcon, disable cursor
  blinking – a blink is a new image twice a second, and the panel would never rest.
- **S2** The device (`/dev/dri/card*`) appears only once the waveform is loaded and checked and the
  panel's INIT update has run. Without a valid waveform it never appears and the panel is never
  driven; the kernel log says why, once.
- **S3** Buffers are dumb buffers (`DRM_IOCTL_MODE_CREATE_DUMB`, `MAP_DUMB`, `mmap`), linear
  (`DRM_FORMAT_MOD_LINEAR`), in system memory (GEM shmem).

## 2. Objects

- **S4** One CRTC, one encoder (`DRM_MODE_ENCODER_NONE`), one connector of type
  `DRM_MODE_CONNECTOR_DPI`, always `connected`.
- **S5** The connector offers exactly one mode, preferred: 1680 × 1264 at 85 Hz, the panel's native
  orientation. The panel's real timing is not in the mode; it is fixed in the driver
  ([hardware.md](hardware.md)). Any other mode is rejected.
- **S6** The connector carries the standard property `panel orientation`: how the panel is mounted
  in the device. Programs that draw upright rotate their planes (S11).
- **S7** Planes: one primary (zpos 0, immutable) and 16 overlays (zpos 1 to 16, fixed per plane).
  No cursor plane. Programs enumerate the planes; the count is not part of the uapi header.

## 3. Planes

- **S8** Formats of every plane: `DRM_FORMAT_XRGB8888` and `DRM_FORMAT_R8`, each with
  `DRM_FORMAT_MOD_LINEAR` (property `IN_FORMATS`).
  - XRGB8888 is the format every program knows. The driver converts it to gray with the standard
    helper `drm_fb_xrgb8888_to_gray8()` (BT.601), as the kernel recommends for grayscale displays.
  - R8 is brightness directly (0 black, 255 white; `drm_fourcc.h`: "direct relationship between
    channel value and brightness"). An e-paper user interface draws in gray and uses R8: a quarter
    of the memory and no conversion.
- **S9** The primary plane always covers the whole CRTC (source = destination = 1680 × 1264 after
  rotation). Overlays may lie anywhere and are clipped at the CRTC's edge.
- **S10** No scaling: source and destination of a plane have the same size (after rotation), else
  `ERANGE` (what the standard helper `drm_atomic_helper_check_plane_state()` reports). No
  transparency: overlays are opaque.
- **S11** The standard property `rotation` per plane with `DRM_MODE_ROTATE_0`, `_90`, `_180`,
  `_270`. The rotation applies to the plane's content; source and damage clips are in buffer
  coordinates.
- **S12** The standard properties `FB_ID`, `CRTC_ID`, `SRC_X/Y/W/H`, `CRTC_X/Y/W/H`, `type`, `zpos`
  (immutable), `IN_FORMATS`, `IN_FENCE_FD`, `FB_DAMAGE_CLIPS`.
- **S13 Deviation:** a driver-specific enum property per plane, **`EPD_CONTENT`**:

  | name | value | meaning |
  |---|---|---|
  | `graphics` | 0 | Text, lines, controls. The default. |
  | `photo` | 1 | A grayscale picture that is to stand exactly as it is. |
  | `motion` | 2 | Follows the finger. The driver *may* trade quality for speed and show images in between coarsely. |

  Why: to choose waveform and cleaning, the driver must know what kind of content an area holds,
  and it refuses to guess that from the pixels. The only standard property in the neighborhood,
  `content type`, is "HDMI specific" (`drm_connector.c`) and applies to a whole connector. The
  names follow that property's terms (Graphics, Photo) where the meaning is the same. A program
  that does not know `EPD_CONTENT` gets `graphics`.

  `motion` is a permission, not a promise. The current driver shows `motion` planes as
  `graphics`; a program must not depend on any visible difference.
- **S14** The content of an area is that of the topmost plane covering it; what no overlay covers
  belongs to the primary.

## 4. Commits

- **S15** An image is an atomic commit (`DRM_IOCTL_MODE_ATOMIC`). Legacy calls (`SETCRTC`,
  `PAGE_FLIP`, `DIRTYFB`) act through the standard helpers exactly like the corresponding atomic
  commit.
- **S16** `DRM_MODE_ATOMIC_TEST_ONLY` checks everything a real commit would check and changes
  nothing.
- **S17 "Taken over":** a commit is complete (event `DRM_EVENT_FLIP_COMPLETE`, out-fence from
  `OUT_FENCE_PTR` signaled) as soon as the driver has taken the content of all its planes into its
  own target image. From then on the buffers belong to the program again. This takes a few
  milliseconds at most and never depends on the panel.

  **Deviation** from "the image is on screen": an e-paper panel needs 0.2 to more than 1 s per
  update and works on separate areas side by side. If the fence waited for that, every commit
  would queue behind the panel. The Rockchip EBC driver proposal makes the same choice (an early
  vblank once the shadow buffer is written).
- **S18** A non-blocking commit while the previous one has not been taken over ends with `EBUSY`
  (standard helper behavior). A blocking commit waits for the previous one to be taken over.
- **S19** Order: the panel shows the commits' images in their order. If commits follow each other
  faster than the panel can draw, it may skip images in between. It never shows an image that no
  commit asked for, and in the end it always shows the image of the last commit.
- **S20** `FB_DAMAGE_CLIPS` is a hint (standard): the driver may still read what lies outside.
  Without clips the whole plane counts as changed. When a plane is switched on or off, moved,
  rotated, or its `EPD_CONTENT` changes, its old and new areas count as changed without the
  program's help.
- **S21** A commit that changes no content drives no pixel and does not switch the panel on.

## 5. Active and inactive

- **S22** `ACTIVE = 0` on the CRTC: the panel turns white and is switched off (DRM convention: a
  disabled CRTC is blank). `ACTIVE = 1`: the next image is drawn in full.
- **S23** The image stays as long as the CRTC is active, also when the system suspends or powers
  off. If it is meant to stay on screen (a sleep or power-off screen), the program declares that
  through the content property: it shows the image as `photo` (S13), and the driver cleans it by
  its rules.

## 6. Suspend and shutdown

- **S24** Before suspend or shutdown, the driver waits until the panel shows the image of the last
  commit (for at most 5 s), and only then powers the panel down. No extra update: a suspend
  between two pages stays calm. User-space programs need no special suspend handling. The same
  holds when the driver is removed.
- **S25** After a resume the image is unchanged; the next update starts from the panel's known
  state.

## 7. Errors

| | case | behavior |
|---|---|---|
| **S26** | format, modifier, position of the primary, unknown enum value | `atomic_check`: `EINVAL` (also with `TEST_ONLY`); scaling: `ERANGE` (S10) |
| **S27** | a hardware fault after the takeover (supply, a lost LUT end, a temperature that cannot be read) | kernel log and a debugfs counter; the target image stays and is shown with the next possible update – the driver tries again by itself once a second; no commit fails because of it |
| **S28** | temperature outside the waveform's ranges | the nearest range (as the vendor driver does) |
| **S29** | no buffer, no memory | `ENOMEM` when the buffer is created, never during a commit |

## 8. Calm updates: an image is one motion

**An update without disturbance is a single calm motion from the old image to the new one:**
everything that changes starts together and ends together; what stays the same stays still; each
pixel goes straight from its old tone to its new one; afterwards the exact target image is on
screen, with no follow-up cleanup. From that follow the rules.

- **S30 An image starts as a whole.** The updates of an image go to the EPDC in the same run of the
  driver, one right after the other – or the whole image waits (S19). One part of an image never
  runs while another part waits. An "image" is what the driver plans: one commit, or several that
  it joins under S19.
- **S31 At most one update per waveform.** An image needs at most two updates: one for all pixels
  in cleaning areas (GC16, every pixel: the photos of the new image, and an image that is to stand
  under S23), and one for all other pixels that change their level, together with their white
  neighbors (GL16, REAGL). All book covers on a page flash in the same panel frame; all text moves
  together.

  **Deviation from the vendor driver**, which sends one update per rectangle. Which pixel belongs
  to which update is recorded in the working buffer (the LUT field of each pixel), not in the
  rectangle. The rectangle the EPDC is told merely encloses the update's pixels and may contain
  others – also those of another running update. Why: the EPDC accepts each update separately and
  the driver waits for every handover before sending the next. A home screen or a library page
  used to need 16 to 30 rectangles per image, and the more handovers, the more staggered the
  updates look.
  Electrically this is the vendor's own mode of operation: in its standard mode the PxP writes the
  LUT number per pixel into the working buffer, leaves the pixels of running LUTs inside the
  rectangle alone (a collision) and reports the rectangle to the EPDC all the same.
- **S32 No pixel twice.** No pixel belongs to two updates of an image. No pixel that a running
  update drives is touched: an image that needs such a pixel waits as a whole (S30). Outside
  cleaning areas only those pixels are driven that change their level, and the white pixels right
  beside them (REAGL, table 1).
- **S33 Prompt.** Between the commit and the panel update lie only the driver's own work and, if
  the panel was off, its supply coming on – both at the same time, not one after the other.
  - The driver's work runs ahead of the system's ordinary work (a thread of its own above normal
    priority); a program that computes does not delay the start.
  - The supply comes on while the driver computes: it is woken as soon as an image is to start,
    and waited for only when the image's pixels are in the working buffer. Order and pauses of the
    power-up sequence are the vendor's, unchanged ([hardware.md](hardware.md), section 4); the
    vendor powers up first and computes afterwards. If the supply does not come on, the image's
    pixels go back to rest and the image waits (S27).
  - The temperature sensor belongs to the supply and reads only while it is on. An image starts
    with the temperature read once its supply is on, not with the reading of the power-up before.
  - An image that changes no level wakes nothing (S21).
- **S34 Measured.** The driver measures the time from an image that meets an idle panel to its
  first update at the EPDC, and how much of that the supply took (section 9).
- **S35 Dwell compensation.** The waveform drives a pixel from black to white with the same pulse
  in every mode, and that pulse drives the pixel less effectively the longer it stayed black. It
  then rests darker than the white around it – and stays there, because white → white is never
  driven. Those are the ghosts: the shadow of what stayed dark for a long time.

  Measured with a camera on the ED070KH3 at 24 to 26 °C, in percent of the luminance below the
  surrounding white:

  | stayed black for | 1 s | 8 s | 30 s | 90 s | 5 min | 15 min | 45 min |
  |---|---|---|---|---|---|---|---|
  | left without compensation | 0.0 | 0.5 | 2.2 | 2.9–3.0 | 3.5 | 3.9 | 4.3 |

  The driver therefore remembers for every black pixel when it was last driven. When an update
  turns it white without driving the white beside it, the pixel gets pulses according to its
  dwell: white → white with table 1 of GL16 (one frame toward black, two toward white, about
  +2.8 %), as an update of the driver's own right after the image's. Between "none" and "every
  pixel", a share of the pixels gets the pulse, spread as an ordered dither over 4 × 4 pixels (not
  resolvable at 300 ppi); pixels that stayed black for a very long time receive up to two pulses.
  With it, at most 0.2 % is left after dwells of 1 s to 90 s (measured on the device).

  - **The curves are measurements of a panel type** (`struct epdc_dwell`, chosen by the panel's
    compatible) and apply from a temperature in degrees Celsius. An unmeasured panel gets no
    compensation rather than a wrong curve.
  - **One curve per temperature band.** What is left, and above all what a pulse does, changes
    where the waveform changes its black → white pulse (ED070KH3: at 27 °C). Below it a pulse
    lifts by about 2.8 %, above it by 3.4 to 3.7 %. An unmeasured temperature uses the nearest
    measured curve.
  - **Only from black (level 0).** From any other level the waveform reaches white through a
    change of direction; such pixels do not end up below (measured: 0.4 to 0.8 % above).
  - **Waiting images go first.** The pulse update queues behind them. Any pixel redrawn dark by a
    newer image no longer owes a pulse.
  - **A cleaning compensates too, and more.** The flash of a cleaning (GC16, every pixel) brings
    the white it finds back brighter than the white it makes out of black (measured: 1.3 to 1.7 %
    even without any dwell). A pixel coming from black gets the flash's share on top of its
    dwell's (`epdc_dwell.flash`). A cleaning that drives black → black counts as driven.
  - **No cleaning where a photo disappears.** A photo of the *new* image whose levels change is
    cleaned. Where a photo disappears, a cleaning used to leave the photo's shape on the white;
    the ordinary update with compensation leaves almost nothing. Where a photo appears over old
    content, the cleaning stays: without it the old content showed through about twice as
    strongly.
  - **No cleaning for large dark-to-light areas.** A flash would leave the shadow of the dark
    area (see above); the ordinary update leaves nothing after a short dwell, and after a long one
    the compensation evens it out.
  - **The clock runs through suspend** (boot time). After nine hours a dwell is simply "long ago".
  - **What this changes in this section:** "nothing is tidied up later" holds for everything that
    was black only briefly. After a long dwell the image's update is followed by a second one that
    slightly lifts just the affected white pixels; without it the target image would stand with
    the shadow of the old one. An image that needs those pixels while the pulse update runs waits
    (S32).
  - To compare on a device, debugfs `epdc_no_dwell` (`Y`) switches the compensation off. There is
    no module parameter: the driver needs no setting to work right.
  - **Not measured:** temperatures below 24 °C and above 30 °C (the nearest curve is used), the
    result of the 27–30 °C curve (extrapolated from measurements, not directly verified with a
    camera), and dwells beyond 45 minutes (the 45-minute value is used).

## 9. Diagnostics (debugfs, not a stable interface)

Under `/sys/kernel/debug/dri/<n>/`:

| file | content |
|---|---|
| `epdc_state` | supply on or off, temperature and range, running LUTs, waiting updates, damage not yet planned, halted |
| `epdc_counters` | images, planned images, updates, cleanings, pulse updates (S35), parts done without an update, lost LUT ends, supply and temperature failures, TCE underruns, how updates were handed to the EPDC; **S34:** `last start us` / `longest start us` and the supply's part of each |
| `epdc_idle` | reading waits until the panel has nothing left to do, for at most 30 s (for tests, measurements and camera shots) |
| `epdc_no_dwell` | `Y` switches dwell compensation off (S35), to measure |

## 10. History

Rules are changed here before the code changes. The changes so far that reversed an earlier rule:

- **S24** once cleaned the whole panel at every suspend. A user interface that suspends between
  pages then flashes once per page. Whether an image stands for long is knowledge about the
  content and comes from above (S23).
- **S31** once also cleaned large dark-to-light areas and the place of a photo that disappeared.
  Both left more behind than they removed; see S35.
- **S13/S7** once carried the number of overlays in the uapi header. Programs enumerate planes.
