#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0
# Copyright (C) 2026 Kuersat Akmaz
"""A synthetic waveform file in the format of the Kobo Libra 2's (mode version 0x58), for the
emulator where the device's own is not at hand (a cloud session, CI). Made up, no device data:
it may be committed and shared.

    test/wave/synthetic.py OUT.fw

Not a physical waveform - never for a panel. Each transition drives its pixels toward their new
level, a few frames per level step (code 1 toward black, 2 toward white, as the EPDC's 4-bit
codes per (table, from, to) in a 512-byte frame); GC16 goes through white first (the flash), GL16
table 1 drives white -> white at the end (REAGL's cleaning). The emulator's panel is ideal without
a fitted model: the pixels land on their levels at the last frame. What the file gives is the
format, the modes and ranges, and plausible durations.

Layout (as drm/epdc_wave.c reads it): a 48-byte header (0x10: mode version, 28-30: extra
information present, 36: LUT flags - 0x0c transition states, 37: modes - 1, 38: ranges - 1, 39:
voltage data kind 0: none), the ranges' lower bounds (ranges + 1 bytes), then the waveform data:
the modes' table offsets (u64), the extra information's offset, per mode the ranges' waveform
offsets, the waveforms (u64 frame count, frames), the extra information (length, name, checksum).
"""
import struct
import sys

BOUNDS = [0, 5, 10, 15, 20, 25, 30, 40]          # deg C: lower bound of each range
# mode: frames (INIT 0, DU 1, GC16 2, GL16 3, GLR16 4, 5 unused by the driver, A2 6)
MODES = [60, 14, 40, 34, 34, 34, 8]
NAME = b"SYNTHETIC - emulator only, not for a panel"
FRAME = 512


def frame_codes(mode, frames, k):
    """the 512 bytes of frame k of mode: 4 tables x 256 (to * 16 + from) 4-bit codes"""
    out = bytearray(FRAME)
    for tab in range(4):
        for to in range(16):
            for frm in range(16):
                c = 0
                if mode == 0:                                  # INIT: everything to white
                    c = 2
                elif mode in (1, 6):                           # DU, A2: straight to black or white
                    c = 1 if to < 8 else 2 if frm != to else 0
                elif mode == 2 and k < frames // 3:            # GC16: through white first
                    c = 2
                else:
                    steps = abs(to - frm)
                    start = frames - 1 - 2 * steps
                    if frm != to and k >= start:
                        c = 1 if to < frm else 2
                    elif tab == 1 and frm == to == 15 and k >= frames - 3:
                        c = 2                                  # REAGL: white -> white, late
                i = to * 16 + frm
                b = tab * 128 + i // 2
                out[b] |= c << (4 if i & 1 else 0)
    return bytes(out)


def build():
    nm, nt = len(MODES), len(BOUNDS)
    head = bytearray(48)
    head[0x10] = 0x58
    head[28:31] = (1).to_bytes(3, "little")            # extra information: yes
    head[36] = 0x0C                                     # transition states (WB_FIELD3 = PTS)
    head[37], head[38], head[39] = nm - 1, nt - 1, 0
    bounds = bytes(BOUNDS) + bytes([BOUNDS[-1] + 10])   # ranges + 1 bytes

    table = 8 * nm + 8                                  # mode offsets, then the extra's
    temps = table
    waves_at = temps + nm * 8 * nt
    waves = bytearray()
    temp_tables = bytearray()
    for m, n in enumerate(MODES):
        w = struct.pack("<Q", n) + b"".join(frame_codes(m, n, k) for k in range(n))
        for _ in range(nt):                             # the same waveform in every range
            temp_tables += struct.pack("<Q", waves_at + len(waves))
        waves += w
    xwi = waves_at + len(waves)
    extra = bytes([len(NAME)]) + NAME
    extra += bytes([sum(extra) & 0xFF])
    data = b"".join(struct.pack("<Q", temps + m * 8 * nt) for m in range(nm))
    data += struct.pack("<Q", xwi) + temp_tables + waves + extra
    return bytes(head) + bounds + data


if __name__ == "__main__":
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    with open(sys.argv[1], "wb") as f:
        f.write(build())
