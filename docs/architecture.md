# Architecture

How the driver is put together, and why. The interface it implements is in
[interface.md](interface.md) (rules S1–S35); what it does electrically is in
[hardware.md](hardware.md).

Contents: [The idea](#the-idea) · [How an EPDC works](#how-an-epdc-works-in-one-minute) ·
[The units](#the-units) · [The life of an image](#the-life-of-an-image) ·
[Threads and locks](#threads-and-locks) · [Power](#power) ·
[Dwell compensation](#dwell-compensation) · [When things go wrong](#when-things-go-wrong) ·
[Toward upstream](#toward-upstream)

## The idea

Three kinds of knowledge meet in an e-paper stack, and each belongs in exactly one place:

| knowledge | examples | lives in |
|---|---|---|
| about the **content** | this is a page of text, this is a book cover, this follows the finger | the program |
| about the **hardware** | waveforms, timing, temperature, when an area must be cleaned, what leaves ghosts | the driver |
| **preferences** | how bright, how large | the user |

The vendor's interface mixes the first two: programs choose waveform modes and decide when to
flash. Here a program only says what an area is (`EPD_CONTENT`), and no hardware number ever
travels upward. That one decision shapes everything below.

The second decision is about size. No unit does more than one job, and every unit that can be
pure – no hardware, no clock, no sleeping – is pure, so that it can be tested exhaustively on its
own.

## How an EPDC works, in one minute

An e-paper pixel has no voltage that means "gray 7". It is *moved* there by a sequence of small
pushes toward black or white, one push per panel frame (11.8 ms at 85 Hz). The sequence depends on
where the pixel is, where it should go, the temperature, and the chosen mode. All those sequences
together are the panel's **waveform** – a file calibrated per panel batch.

The i.MX6SLL's EPDC plays waveforms in hardware:

- It reads a **working buffer** with one 16-bit word per pixel:
  `LUT[15:10] · state[9:8] · next level[7:4] · current level[3:0]`.
- An **update** names a rectangle, a waveform mode and one of 64 **LUT**s (slots). For every
  frame of the waveform the EPDC drives, inside the rectangle, each pixel whose word carries that
  LUT number, from its current to its next level.
- Up to 63 updates run concurrently. Once running, an update cannot be cancelled. A pixel may
  belong to only one running update.
- When an update ends, the EPDC raises an interrupt for its LUT.

The waveform modes this driver uses:

| mode | used for | on the ED070KH3 at room temperature |
|---|---|---|
| INIT | once at start: the whole panel to a known white | – |
| GC16 | cleaning: every pixel through black and white to its level (a visible flash) | about 0.4 s |
| GL16 | ordinary changes: only pixels whose level changes move; with REAGL's table 1 for their white neighbors | about 0.3 s |

## The units

```mermaid
flowchart TB
    subgraph drm["DRM side"]
        kms["epdc_kms<br/><i>KMS objects, plane states, damage</i>"]
        compose["epdc_compose<br/><i>planes → one gray image</i>"]
    end
    subgraph work["at work"]
        run["epdc_run<br/><i>lock · worker · interrupt · watchdog</i>"]
    end
    subgraph pure["pure logic (KUnit)"]
        engine["epdc_engine<br/><i>images → updates</i>"]
        policy["epdc_policy<br/><i>what to clean, which mode</i>"]
        sched["epdc_sched<br/><i>queue, LUT slots, who waits</i>"]
        wb["epdc_wb<br/><i>working buffer words</i>"]
        dwell["epdc_dwell<br/><i>measured ghost curves</i>"]
        region["epdc_region · epdc_rect<br/><i>geometry</i>"]
        wave["epdc_wave<br/><i>waveform file</i>"]
    end
    subgraph machine["the machine"]
        hw["epdc_hw<br/><i>registers</i>"]
        power["epdc_power<br/><i>supplies, clocks, XON, VCOM, temperature</i>"]
    end
    drv["epdc_drv<br/><i>probe, suspend, shutdown</i>"]
    kms --> compose
    kms -- "screen: begin / show" --> run
    run --> engine
    engine --> policy & sched & wb
    wb --> dwell
    policy & sched & wb --> region
    engine -- "struct epdc_engine_hw" --> run
    run --> hw & power
    drv --> kms & run & hw & power & wave
```

| unit | one job | knows nothing about |
|---|---|---|
| `epdc_drv` | the platform driver: resources, waveform, bring-up, suspend, shutdown | how an image becomes updates |
| `epdc_kms` | the KMS objects; turns a commit into "this gray image, this damage, these photo areas" | waveforms, the panel's state |
| `epdc_compose` | composes rotated, opaque planes into one image in native panel pixels | DRM (it works on plain arrays) |
| `epdc_run` | puts the engine to work: one lock, one worker thread, the interrupt, the watchdog | policy |
| `epdc_engine` | from images to updates: plans, queues, merges, starts, settles | hardware (it calls five function pointers) |
| `epdc_policy` | decides per image what is cleaned (GC16) and what merely changes (GL16), per 16 × 16 cell | the working buffer, LUTs |
| `epdc_sched` | the queue: which update may start, which must wait for which, LUT slots | pixels |
| `epdc_wb` | the working buffer's words: merge an update's pixels, settle them when it ends | why an update exists |
| `epdc_dwell` | how many compensation pulses a pixel is owed after how long in black | time (it is told), hardware |
| `epdc_wave` | checks and reads the waveform file | the EPDC |
| `epdc_hw` | writes registers, exactly as [hardware.md](hardware.md) lists | everything above |
| `epdc_power` | supplies, clocks, XON, VCOM and temperature, in the vendor's order | everything above |

Two seams make this testable. `struct epdc_screen` (begin/show) is all `epdc_kms` knows of the
panel, so the KMS side is tested against a fake screen. `struct epdc_engine_hw`
(wake/power_on/idle/temperature/submit) is all the engine knows of the machine, so the engine is
tested against a fake that records what it was asked.

### Design rules and where new code goes

The driver follows a ports-and-adapters split adapted to C and the kernel:

- **The pure core stays plain.** `epdc_engine`, `epdc_policy`, `epdc_sched`, `epdc_wb`,
  `epdc_dwell`, `epdc_wave`, `epdc_region`, `epdc_rect`, and `epdc_compose` never touch MMIO
  registers, clocks, regulators, mutexes, workqueues, or wall-clock time. Anything from outside
  arrives as plain values (`epdc_engine_clock()`, `struct epdc_frame`) or through a port
  (`struct epdc_engine_hw`).
- **Driving side vs. driven side.** `epdc_kms` (driving adapter, DRM/KMS) talks only to
  `struct epdc_screen`. `epdc_hw` and `epdc_power` (driven adapters, registers and supplies) know
  nothing about policy or scheduling. `epdc_run` and `epdc_drv` are the composition root that wire
  everything together.
- **Where changes go:**
  - *A new panel:* add its timing table entry in `drm/epdc_hw.c` (documented in
    [hardware.md](hardware.md)) and its measured dwell curves in `drm/epdc_dwell.c` only if
    measured.
  - *A new update-planning rule:* add a rule entry in `drm/epdc_policy.c` and test it in
    `drm/tests/epdc_policy_test.c`.
  - *An interface change:* specify a new numbered rule in [interface.md](interface.md) and a check
    in `test/contract/contract.c` before implementing it in `drm/epdc_kms.c`.
  - *Any electrical change:* document the source and reason in [hardware.md](hardware.md) first.

## The life of an image

```mermaid
sequenceDiagram
    autonumber
    participant P as program
    participant K as epdc_kms
    participant R as epdc_run (worker)
    participant E as epdc_engine
    participant S as supply
    participant C as EPDC
    P->>K: atomic commit (planes, damage, EPD_CONTENT)
    K->>K: compose damaged area into the drawn image
    K-->>P: flip event, out-fence (S17) – milliseconds
    K->>R: kick
    R->>E: show(damage, photo areas), run
    E->>E: plan: cells to clean (GC16), pixels that change (GL16)
    E->>S: wake – the supply starts coming on
    E->>E: merge the image's pixels into the working buffer
    E->>S: power_on – wait for what is left of it
    E->>E: read the temperature again, pick the range
    E->>C: submit update 1 (cleaning), then update 2 (the rest)
    C-->>R: interrupt: LUT ended
    R->>E: done(LUT): its pixels settle – or are owed a pulse (S35)
    E->>S: idle – supply off
```

Steps 2 to 3 are all a commit waits for. Steps 7 and 8 overlap in time: the supply needs tens of
milliseconds to come up, and the driver uses them to compute (S33).

**What "plan" decides** (`epdc_policy`, per image):

- A photo area of the new image whose levels change is *cleaned*: GC16 on every pixel of it.
- So is the whole panel when the image is to stand (the CRTC going inactive, S22).
- Everything else that changes its level is driven with GL16, each pixel straight from old to new,
  together with the white pixels right beside it (REAGL's table 1, which removes the faint edge a
  moving neighbor leaves on white).
- Pixels that keep their level are not driven at all.

That gives at most two updates per image (S31). Both sets of pixels go into the working buffer
first, then both updates go to the EPDC back to back – or, if a pixel the image needs is still
being driven, the whole image waits (S30, S32).

**What "wait" means** (`epdc_sched`): a waiting image holds no LUT and has touched no pixel. The
next image is planned only when no waiting update meets its damage; until then the damage of
further commits collects, and intermediate images are skipped (S19).

## Threads and locks

| context | does | may block on |
|---|---|---|
| the committing task | `epdc_kms`: composes into `run->drawn`, records damage | `run->screen` only – never on the panel |
| the worker (`kthread_worker` "libra-epdc", nice −10) | everything of the engine: take over what was drawn, plan, merge, start, settle | `run->lock`, the supply coming on |
| the interrupt handler | acknowledges ended LUTs, ORs them into `run->done`, queues the worker | nothing |
| the watchdog (delayed work on the worker) | finds LUTs whose end interrupt never came; retries after a supply failure | `run->lock` |
| `system_highpri_wq` | `epdc_power_wake()`: lets the supply come on while the worker merges | `power->lock` |

Three locks, always taken in this order:

```
run->lock   →   run->screen
run->lock   →   power->lock
```

`run->lock` guards the engine and everything it owns. `run->screen` guards only the hand-over
point between a commit and the worker (the drawn image and its damage); a commit takes nothing
else, which is why it never waits for the panel. `power->lock` serializes supply on/off and the
temperature.

The engine itself has no locking and no notion of time: the worker tells it the time
(`epdc_engine_clock()`), and every call into it is made under `run->lock`.

**Losing no LUT end.** The interrupt handler and the watchdog can race: a LUT may end just as the
watchdog checks. The watchdog reads the EPDC's active LUTs first, then waits for any in-flight
handler to finish (`synchronize_irq()`), then reads what the interrupt saw. A LUT that ends in
between is in one of the two sets; a LUT that is in neither is lost and is ended by the watchdog.
No completion can arrive later for a LUT that was ended this way – it would otherwise end the
*next* update that gets the same slot.

## Power

The panel's supplies are on only while an update runs. The sequence, the pauses and the VCOM
arithmetic are the vendor's ([hardware.md](hardware.md), section 4).

- **Power-on** happens in two steps: `wake` as soon as an image is ready to start (asynchronous),
  and `power_on` once its pixels are merged (waits for the rest). On a Libra 2 the supply takes
  about 55 ms; the merge usually hides most of it.
- **Power-off** happens immediately when the engine has nothing running and nothing waiting.
- **Before suspend, shutdown and removal** the driver waits for running updates (at most 5 s) and
  only then powers the supply down. A waveform is never cut off by its own driver.
- **After resume** the EPDC has lost its registers; they are re-initialized before anything starts.
  The working buffer still describes what the panel shows.

## Dwell compensation

The longest section of [interface.md](interface.md) (S35) is about ghosts, because the cause was
found by measuring rather than guessing. In short:

```mermaid
flowchart LR
    a["pixel driven<br/>to black"] --> b["stamp: when<br/>(16 bits per pixel)"]
    b --> c["...stays black..."]
    c --> d["update drives it<br/>black → white"]
    d --> e{"how long<br/>was it black?"}
    e -- "≤ 2 s" --> f["nothing owed"]
    e -- "longer" --> g["share of pixels<br/>from the measured curve<br/>(4×4 ordered dither)"]
    g --> h["pulse update:<br/>white → white, GL16 table 1"]
```

- `epdc_wb` keeps, beside the working buffer, 16 bits per pixel: for a black pixel the time it
  turned black, for a white pixel the pulses it is still owed.
- When an update that turned pixels white ends, `epdc_engine` asks `epdc_dwell` for the share that
  matches each pixel's dwell and the panel's temperature, and queues one update of its own behind
  the images that wait.
- The curves are data, measured per panel type with a camera (`epdc_dwell.c`, with dates and
  conditions). A panel without measurements gets no compensation.
- The 16-bit stamps would wrap after 18 hours. The engine refreshes them every four hours of its
  clock and treats every stamp as "long ago" once more than nine hours have elapsed between checks
  (a long suspend), so that no old pixel ever looks freshly driven.

## When things go wrong

Nothing here makes a commit fail (S27); the target image stays and is shown as soon as possible.

| fault | what the driver does | where it shows |
|---|---|---|
| the supply does not come on | the image's pixels go back to rest, the image stays queued, the engine is run again every second | `power failed` |
| a LUT's end interrupt never comes | the watchdog ends the LUT after 3 s (the longest waveform takes 1.2 s) | `lost`, kernel log |
| the temperature cannot be read | the last reading stays | `temperature failed`, kernel log (rate-limited) |
| no temperature sensor in the device tree | 20 °C, said once in the kernel log | `temperature failed` |
| VCOM out of range, or the regulator refuses it | the panel does not come on (as a supply failure) | kernel log |
| the EPDC's data FIFO runs dry | counted; the panel keeps running | `underruns`, kernel log |
| the waveform file is invalid, or lacks a mode the driver drives | probe fails; the panel is never driven | kernel log |
| the EPDC does not leave its reset, a clock cannot be set | probe fails | kernel log |

Counters are in debugfs `epdc_counters`.

## Toward upstream

The driver is developed out of tree and follows the kernel's rules where it can
(`checkpatch --strict` clean, KUnit, a schema-checked binding). An honest list of what a
submission to dri-devel would still have to settle:

1. **`EPD_CONTENT`** is a driver-private KMS property. Upstream expects a generic, documented
   property with an open user and IGT coverage. The need is real for every e-paper controller;
   the shape would have to be agreed with the other e-paper efforts.
2. **The waveform from the boot loader** arrives through two unprefixed kernel parameters
   (`waveform_p=`, `waveform_sz=`) because that is what the vendor's U-Boot passes. A
   `reserved-memory` node referenced by `memory-region` would be the proper description.
3. **The binding** names the temperature sensor's thermal zone by a string
   (`fsl,epd-thermal-zone`), since the kernel has no in-kernel consumer interface for thermal
   zones by reference; and it puts the panel's supplies and the XON line on the controller node,
   where a reviewer may want them on the panel.
4. **The panel** is found by its compatible in a table inside the driver, with its timing; there
   is no `drm_panel` and no port/endpoint graph.
5. **Naming**: the driver, its Kconfig symbol and its files are named after the project, not
   after the SoC block.
6. **Scope**: one SoC, one panel, one waveform file version (0x58).
7. **`epdc_regs.h`** is the vendor's header, trimmed only lightly.

None of these affects how the driver behaves on the device it was written for.
