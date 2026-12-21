# Agent and Contributor Guidelines

This repository is a Linux DRM/KMS driver (`libra-epdc`) for the NXP i.MX6SLL e-paper display
controller (EPDC). These rules apply to every human contributor and every AI coding agent working
on this codebase, including review subagents.

## Core design rules

1. **Responsibility first.** Before writing code, decide which unit owns it:
   - Anything requiring **hardware knowledge** (waveforms, timing, temperature, orientation, when
     an area needs cleaning, ghost compensation) belongs in the driver.
   - Anything requiring **content knowledge** (a page, a menu, a book cover) belongs in user space.
   - Put logic where it belongs rather than where it is easiest to drop in. Never leak hardware
     numbers or waveform modes across the DRM boundary.
2. **Keep the core pure.** `epdc_engine`, `epdc_policy`, `epdc_sched`, `epdc_wb`, `epdc_dwell`,
   `epdc_wave`, `epdc_region`, `epdc_rect`, and `epdc_compose` do not touch hardware, sleep, lock,
   or read wall-clock time on their own. Pass outside inputs in as plain values (for example,
   time via `epdc_engine_clock()`) or through narrow ports (`struct epdc_screen` and
   `struct epdc_engine_hw`). See [docs/architecture.md](docs/architecture.md).
3. **Electrical safety boundary.** Never change clocks, panel timing, data bus width, power
   sequence order or pauses, VCOM arithmetic, XON timing, or hardware register values without
   documenting the source and reason in [docs/hardware.md](docs/hardware.md) first.
4. **Interface first.** Any externally visible change begins as a numbered rule in
   [docs/interface.md](docs/interface.md) with a check in `test/contract/contract.c`.
5. **Small units, one job each.** Open for extension, closed for modification: add a new unit,
   panel table entry, or policy rule rather than carving special cases into existing units.
6. **React to states, not edges.** Behaviour must hold however a state was reached, including
   at start-up and after resume.

## Testing rules

- **Test first.** Red, green, tidy. Every bug fix starts with a failing test that reproduces it.
- **A hard-to-read test points at the design first.** If a test needs positional `NULL`s, bare
  booleans, sentinel numbers (`-1`), raw byte offsets, or deep setup, improve the unit's
  interface before bending the test.
- Follow the full test-writing rules and review checklist in
  [docs/testing.md](docs/testing.md#how-tests-are-written-here) before writing or reviewing any
  test.
- Keep every KUnit test function signature (`static void <name>(struct kunit *test)`) on a single
  line within 100 columns so `checkpatch.pl --strict` reports zero checks.

## Verification

Run these checks before considering a change complete:

```sh
sh test/kunit.sh <linux-tree>        # all KUnit suites on 32-bit ARM (QEMU)
sh test/submission.sh <linux-tree>   # checkpatch.pl --strict: 0 errors, 0 warnings, 0 checks
sh test/wave/test.sh                 # waveform parser on synthetic file
```

When touching code outside the pure KUnit units (`epdc_drv.c`, `epdc_run.c`, `epdc_power.c`,
`epdc_debugfs.c`), also verify a warning-free `make W=1` build against the target kernel tree.
When touching `bindings/`, run `make dt_binding_check DT_SCHEMA_FILES=fsl,imx6sll-epdc.yaml`.

## Reporting and hygiene

- **Always state what was verified and what was not** in commit messages, pull requests, and
  summaries (for example, whether changes were tested in KUnit, in an emulator, or on real
  hardware).
- **No device data, ever.** Never commit waveform binaries, VCOM values, serial numbers, raw
  device register dumps, or logs extracted from a physical device. Use `test/wave/synthetic.py`
  and in-memory test waveforms only.
- **Kernel coding style.** Follow standard Linux kernel C style, plain English comments explaining
  *why*, and DCO sign-off (`git commit -s`). See [CONTRIBUTING.md](CONTRIBUTING.md).
