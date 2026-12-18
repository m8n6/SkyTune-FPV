#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Offline R5-R8 DDC check with two synthetic HDZero fixtures and hdz_replay.

No device or transmitter is used. Four time/frequency-shifted copies are mixed
before ADC rounding. The decoder runs sequentially, without a forced band.
"""

import argparse
from contextlib import ExitStack
import json
import math
from pathlib import Path
import re
import subprocess
import tempfile
from typing import NamedTuple

import numpy as np
from scipy.signal import firwin, upfirdn


FS = 160_000_000
LO = 5_861_500_000
M = 4
BLOCK = 128_000                    # samples at 40 MS/s
BLOCKS = 50                       # 160 ms, 9.6 frame periods
HALF = 64                         # FIR group delay at 160 MS/s
GUARD = 2 * HALF // M             # context for both filters on each side
TAPS = firwin(2 * HALF + 1, 16e6, fs=FS, window=("kaiser", 8.6)).astype(np.float32)


class Channel(NamedTuple):
    name: str
    mhz: int
    fixture: str
    mode: str
    start: int
    shift_hz: int
    expected_hz: int


# make_fixtures.cpp gives hdz.cs16 +50 kHz and hdz540.cs16 0 Hz. Distinct
# residuals let us detect even a swap between two streams of the same mode.
CHANNELS = (
    Channel("R5", 5806, "hdz.cs16", "720p60", 64, 0, 50_000),
    Channel("R6", 5843, "hdz540.cs16", "540p60", 41_123, 0, 0),
    Channel("R7", 5880, "hdz.cs16", "720p60", 87_013, -75_000, -25_000),
    Channel("R8", 5917, "hdz540.cs16", "540p60", 173_321, 25_000, 25_000),
)
MUTED = "R6_muted"


def oscillator(hz):
    # All offsets complete an integer number of turns per block. Reusing
    # this table therefore preserves phase across block boundaries.
    if hz * BLOCK * M % FS:
        raise ValueError("nonperiodic oscillator for this block size")
    n = np.arange(-HALF, M * BLOCK + HALF, dtype=np.float64)
    return np.exp((2j * np.pi * hz / FS) * n).astype(np.complex64)


def interpolate(source, start):
    # Read real neighbours instead of resetting either FIR at a block edge.
    raw = source[start - GUARD:start + BLOCK + GUARD]
    if raw.shape != (BLOCK + 2 * GUARD, 2):
        raise ValueError("short CS16 fixture")
    x = raw.astype(np.float32).view(np.complex64).ravel()
    y = upfirdn(TAPS * np.float32(M), x, up=M)
    # Group delay plus one guard consumed, leaving HALF wide samples
    # on each side of the useful block for the receive FIR.
    return y[2 * HALF:4 * HALF + M * BLOCK]


def adc(x):
    # Fixed gain for both experiments, for all channels and all blocks.
    z = np.ascontiguousarray(x * np.float32(0.125), dtype=np.complex64)
    iq = z.view(np.float32)
    np.rint(iq, out=iq)
    clipped = np.count_nonzero((iq < -8192) | (iq > 8191))
    np.clip(iq, -8192, 8191, out=iq)
    return z, int(clipped)


def receive(wide, mixer, out):
    z = upfirdn(TAPS, wide * mixer, down=M)[GUARD:GUARD + BLOCK]
    iq = np.ascontiguousarray(z, dtype=np.complex64).view(np.float32)
    energy = float(np.sum(iq * iq, dtype=np.float64))
    np.rint(iq, out=iq)
    np.clip(iq, -32768, 32767, out=iq)
    iq.astype("<i2").tofile(out)
    return energy


def render(samples, files):
    inputs = {name: np.memmap(samples / name, dtype="<i2", mode="r").reshape(-1, 2)
              for name in {c.fixture for c in CHANNELS}}
    insert, tune = {}, {}
    for c in CHANNELS:
        offset = c.mhz * 1_000_000 - LO
        insert[c.name] = oscillator(offset + c.shift_hz)
        tune[c.name] = oscillator(-offset)
    clipped = 0
    energies = dict.fromkeys(files, 0.0)
    with ExitStack() as stack:
        outputs = {key: stack.enter_context(path.open("xb")) for key, path in files.items()}
        for block in range(BLOCKS):
            composite = np.zeros(M * BLOCK + 2 * HALF, dtype=np.complex64)
            for c in CHANNELS:
                wave = interpolate(inputs[c.fixture], c.start + block * BLOCK)
                wave *= insert[c.name]
                if c.name == "R6":
                    target = wave
                else:
                    composite += wave
            # Negative control removes just R6 before the common ADC. Both
            # neighbours and the remaining fourth signal are still present.
            absent, clips = adc(composite)
            clipped += clips
            energies[MUTED] += receive(absent, tune["R6"], outputs[MUTED])
            wide, clips = adc(composite + target)
            clipped += clips
            for c in CHANNELS:
                energies[c.name] += receive(wide, tune[c.name], outputs[c.name])
    for path in files.values():
        if path.stat().st_size != BLOCK * BLOCKS * 4:
            raise RuntimeError(f"incorrect CS16 length: {path.name}")
    ratio = max(energies[MUTED], 1e-30) / max(energies["R6"], 1e-30)
    return clipped, 10 * math.log10(ratio)


def replay(executable, path):
    proc = subprocess.run([str(executable), str(path), "--offset", "0"],
                          text=True, capture_output=True, check=True, timeout=60)
    m = re.search(r"^frames (\d+) locked ([01]) carrier ([+-]?\d+) Hz .*?"
                  r"dropped (\d+) mode (\S+)", proc.stdout, re.MULTILINE)
    if not m:
        raise RuntimeError(f"unrecognized hdz_replay status: {proc.stdout[:250]!r}")
    return dict(frames=int(m[1]), locked=bool(int(m[2])), carrier_hz=int(m[3]),
                dropped=int(m[4]), mode=m[5])


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("samples", type=Path)
    parser.add_argument("hdz_replay", type=Path)
    args = parser.parse_args()
    names = [c.name for c in CHANNELS] + [MUTED]
    with tempfile.TemporaryDirectory(prefix="xr1710g-quad-") as tmp:
        files = {key: Path(tmp) / (key + ".cs16") for key in names}
        clipped, residual = render(args.samples, files)
        decoded = {key: replay(args.hdz_replay.resolve(), path) for key, path in files.items()}

    for c in CHANNELS:
        r = decoded[c.name]
        r["passed"] = (r["locked"] and r["mode"] == c.mode and 8 <= r["frames"] <= 10
                       and r["dropped"] == 0 and abs(r["carrier_hz"] - c.expected_hz) < 1000)
    negative = decoded[MUTED]
    negative["residual_db"] = round(residual, 2)
    negative["passed"] = not negative["locked"] and negative["frames"] == 0 and residual < -40
    passed = not clipped and all(r["passed"] for r in decoded.values())
    print(json.dumps(dict(test="synthetic quad DDC, sequential replay", passed=passed,
                          lo_hz=LO, wide_sps=FS, channel_sps=FS // M, adc_bits=14,
                          clipped_components=clipped, seconds=BLOCKS * BLOCK * M / FS,
                          channels=decoded)))
    return 0 if passed else 1


if __name__ == "__main__":
    raise SystemExit(main())
