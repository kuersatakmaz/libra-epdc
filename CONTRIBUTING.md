# Contributing

Thanks for taking a look. This is a small driver with strict engineering rules; they are what
keep the panel safe and the code readable.

## Design and review rules

1. **Responsibility first.** Before writing code, decide which unit owns the responsibility.
   Anything that needs knowledge about the *hardware* (waveforms, timing, temperature, when an
   area must be cleaned) belongs in the driver. Anything that needs knowledge about the *content*
   (a page, a menu, a cover) belongs in the program. The user gets preferences, never mechanisms.
   Put logic where it belongs, not where it is easiest to drop in — do not take architectural
   shortcuts.
2. **The interface is fixed before the implementation.** A visible change starts as a numbered
   rule in [docs/interface.md](docs/interface.md), with a test that every implementation has to
   pass.
3. **Nothing electrical changes without [docs/hardware.md](docs/hardware.md).** Clocks, timing,
   the data bus, the power sequence, VCOM, XON and temperature are done as the vendor's driver
   does them. A change there needs a source and a reason, written down first.
4. **Test first.** Red, green, tidy. A bug fix begins with the test that shows the bug. Follow
   the test-writing rules and review checklist in
   [docs/testing.md](docs/testing.md#how-tests-are-written-here).
5. **Small units, one job each.** If a unit can be pure, it is, and it gets KUnit tests (see
   [docs/architecture.md](docs/architecture.md#design-rules-and-where-new-code-goes)). Open for
   extension, closed for modification: a new need is a new unit or a new rule, not an exception
   carved into an existing one.
6. **React to states, not to edges.** A state holds however it was reached, start-up included.
7. **Say what was verified and what was not** – in commit messages, in documentation, in reviews.

## No device data, ever

Waveform files, VCOM values, serial numbers, register dumps or logs from a real device do not
belong in this repository, its issues or its pull requests – not as files, not as hex in a
comment, not as "just these few numbers" in a commit message. Measurements you took yourself with
your own instruments (as in `drm/epdc_dwell.c`) are welcome, with date and conditions.

## Before opening a pull request

```sh
test/kunit.sh <linux>           # all green
test/submission.sh <linux>      # checkpatch --strict: no errors, warnings or checks
test/wave/test.sh
```

- Kernel coding style; comments say why, in plain English.
- One logical change per commit, with a message that explains the reason.
- Sign your commits off (`git commit -s`): the
  [Developer Certificate of Origin](https://developercertificate.org/) applies.
- New panels: add the timing to `epdc_hw.c` with its source, and dwell curves to `epdc_dwell.c`
  only if you measured them.
- Using an AI coding agent? Point it at [AGENTS.md](AGENTS.md) (also loaded automatically via
  [CLAUDE.md](CLAUDE.md)).

## License

By contributing, you agree that your changes are licensed under the SPDX identifier of the files
you modify (GPL-2.0 for the driver).
