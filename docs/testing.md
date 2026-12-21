# Testing

What is tested, how to run it, and – just as important – what is **not** verified.

## The layers

| layer | what it checks | runs on | how |
|---|---|---|---|
| **KUnit** (`drm/tests/`, 163 cases) | every pure unit on its own: geometry, regions, the waveform parser, working-buffer words, the queue, the policy, dwell compensation, the engine against fake hardware, the KMS side against a fake screen, the register values of [hardware.md](hardware.md) | QEMU, 32-bit ARM – the device's architecture | `test/kunit.sh <linux>` |
| **Contract tests** (`test/contract/contract.c`) | every rule of [interface.md](interface.md) that can be seen from outside, through plain `ioctl`s on `/dev/dri/card0`; each check names its rule | a full-system emulator, or the device | build it for the target, run as root |
| **Contract test self-check** (`test/contract/vkms/selfcheck.sh`) | the contract tests themselves, against the kernel's virtual KMS driver: whatever the standard defines must pass there too | QEMU, x86 | `selfcheck.sh <linux>` |
| **Waveform parser** (`test/wave/test.sh`) | the driver's parser, unchanged, as a host program on a synthetic file in the device's format | host | `test/wave/test.sh` |
| **Kernel rules** (`test/submission.sh`) | the driver as a series of two patches (binding, then driver with its hooks) through `checkpatch.pl --strict` | host | `test/submission.sh <linux>` |
| **Binding** | the device tree binding and its example against dtschema | host | `make dt_binding_check DT_SCHEMA_FILES=fsl,imx6sll-epdc.yaml` |
| **Full system** | the driver in a booted kernel on an emulated Libra 2: registers after real updates against the vendor driver's, updates per image, pixels in two updates, start under load, suspend and resume | emulator of the companion system project (not part of this repository) | – |
| **The device** | daily use on a Kobo Libra 2 | the real thing | – |

## Running the unit tests

```sh
# needs arm-linux-gnueabihf-gcc, qemu-system-arm, python3, flex, bison, bc
test/kunit.sh ~/src/linux-7.2.9
# one suite, or one case:
test/kunit.sh ~/src/linux-7.2.9 'libra-epdc-engine'
test/kunit.sh ~/src/linux-7.2.9 'libra-epdc-engine.power_failure_reverts_pixels_requeues_job_and_retries_on_next_run'
```

The script works on a hard-linked copy of the kernel tree; your tree stays untouched.

CI (`.github/workflows/tests.yml`) runs the unit tests, the waveform parser test and checkpatch
on every push.

## How tests are written here

These rules apply to every test in this repository (KUnit suites, host tests, and contract tests)
and should be checked in every review.

### 0. A hard-to-read test points at the design

If a test cannot be written cleanly under these rules, suspect the design of the unit first, not
the rule. The test is the first caller of the code: where it has to bend, every other caller bends
too.

| What the test needs | What the design likely lacks |
|---|---|
| `NULL`s or positional arguments whose meaning you must look up | A named request/options struct or distinct functions per case |
| A sentinel (`-1`, `0`, `""`) to mean "none" or a second mode | Two functions or an explicit tagged type |
| Raw byte offsets, bitmasks or magic indices | Named constants or small domain accessors in the unit's header |
| Peeking into private fields to verify an outcome | An observable return value, counter or query on the unit |
| A large setup to check one small rule | Smaller, pure units testable with two or three values |
| A branch on wall-clock time, randomness or machine state | That input passed in explicitly (such as `epdc_engine_clock()`) |
| Heavy mocking or deep fixture wiring | A smaller unit, or a narrow port (`epdc_screen`, `epdc_engine_hw`) |

Fix the interface first, then write the test. Bend a rule only after ruling out a design fix, and
explain why in the review.

### Readability and structure

- **Test first.** A new interface rule starts in [interface.md](interface.md), then a test that
  fails for the right reason, then the implementation. A bug fix starts with the test that shows
  the bug.
- **Readable before short.** A reader should understand what a test checks and why it expects its
  result without scrolling up to decode shared fixtures, constants or helpers.
- **The name is the rule.** Name every test as a domain sentence stating the rule it checks
  (`stay_cleans_whole_panel_even_when_unchanged`), never a vague noun with a comment above it
  (`test_stay`, `test_merge`, `test_refused`). Keep KUnit test signatures
  (`static void <name>(struct kunit *test)`) on a single line within 100 columns for
  `checkpatch.pl --strict`.
- **Names instead of comments.** What a comment would say goes into variable and helper names
  (`box_with_halo`, `slept_past_16bit_wrap`, `unaligned_cover`). Never name variables `a`, `b`,
  `c` and explain them in comments. Reserve comments for *why* a case exists when no name can say
  it (a spec rule, hardware quirk or regression cause).
- **Words of the domain.** Name values, actions and assertions in domain terms (`show_with_photo`,
  `expect_pixel_halo`, `expect_running_luts`), not bit encodings (`shadow[16 * W + 15]`,
  `luts == 6`). In format or register tests, the format/register layout *is* the domain: use named
  constants (`EPDC_WAVE_OFF_MODES`, not `f[37]`).
- **What matters is in the test, and nothing else.** Everything a test depends on is visible in
  its body. Unrelated background state comes from small helpers with sensible defaults, and a
  default never hides a value that matters to the test.
- **Concrete values, unless the relation is the point.** Write `rect(16, 16, 8, 8)` rather than
  arithmetic the reader must evaluate mentally. When the relation itself is what is checked
  ("one pixel beside the photo", "1 s after the refresh"), express the relation directly.
- **No silent arguments.** Never pass positional booleans, `NULL`s, or sentinel numbers whose
  meaning must be looked up (`show(r, box, NULL, 0, false)`). In C, use distinct helpers
  (`show_area`, `show_to_stay`), designated struct initialisers, or named enums/constants.
- **Every deliberate trick has a name.** When setup is intentionally unusual (wrapping a 16-bit
  dwell stamp, overlapping a photo by one pixel, feeding out-of-bounds damage), name the variable
  or helper after the trick so it never looks accidental.
- **Assertions speak and never reuse production logic.** Hide encoding checks behind shared domain
  assertion helpers with clear failure messages (`KUNIT_EXPECT_EQ_MSG`). Never compute an expected
  value by calling the unit under test.
- **One behaviour, visible structure.** Each test checks **one** behaviour; never re-initialise a
  fresh fixture mid-test to check a second rule — split it into its own test. Separate setup,
  action and check with blank lines. Multiple examples of a single rule work well as a small table
  of cases.
- **No device data.** Tests run on synthetic waveforms (`test/wave/synthetic.py`, and the files
  the KUnit tests build in memory). Nothing read from a real device is in this repository.

### Review checklist (smells to reject)

- A vague noun test name (`test_merge`, `test_check`) paired with a comment stating the rule.
- Variables named `a`, `b`, `c` or `r1`, `r2` explained by inline comments.
- Trailing booleans, `NULL`s, or `-1` sentinels in test or helper calls.
- A test that re-initialises the system under test midway to check an unrelated rule.
- A wall of setup and assertions with no blank lines separating setup, action and check.
- An assertion that calls the unit under test to compute the expected value.
- Having to scroll to the top of the file to know why a number in an assertion is right.

### Working method

1. Write the test name as the rule, then the expected outcome in domain words, then the minimal
   setup it needs.
2. When a test is awkward to write or read, apply rule 0 first. When you fix a readability smell,
   check sibling tests for the same kind of smell and clean them up together.

## What is verified where

| claim | unit tests | emulator | device |
|---|---|---|---|
| the interface rules S1–S29 | parts | yes (contract tests) | used daily; the contract tests have not been run there |
| an image is at most two updates, no pixel twice (S30–S32) | yes | yes | seen, not instrumented |
| a commit never waits for the panel (S17) | yes | yes | yes (`epdc_counters`, S34) |
| register values equal the vendor driver's | yes | yes | – |
| power sequence order and pauses | – | – | by reading both drivers ([hardware.md](hardware.md)); no oscilloscope measurement exists |
| dwell compensation removes ghosts (S35) | the arithmetic | – | measured with a camera at 24–27 °C; computed, not measured, for 27–30 °C |
| recovery from a lost LUT end, a failing supply | yes (engine) | – | not provoked |
| races between interrupt, watchdog and suspend | – (by design and review) | – | – |

The last two rows are the honest limit of this table: concurrency in `epdc_run` and the teardown
paths in `epdc_drv` are covered by reasoning and review, not by a test that can fail.

## Static checks

`make W=1` builds the driver without warnings. `sparse` and `smatch` need current versions for
Linux 7.2 (a distribution's sparse 0.6.4 refuses the tree); run them with
`make C=2 CHECK=...` on `drivers/gpu/drm/libra-epdc/` when you have them.
